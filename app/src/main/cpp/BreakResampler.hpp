// BreakResampler.hpp
// Adapter between the JNI layer and the DSP core. Owns the 6D engine, the audio core,
// a copy of the loaded break for waveform display, and the optional Rössler source.
//
// Threading:
//   control thread  : loadBreak, setSliceCount, setSmoothing, getWaveformPeaks, ... (caller locks)
//   audio thread    : processBlock, telemetry (caller holds the same lock, via try_lock)
#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>
#include "BreakcoreResamplerCore.hpp"
#include "GeomagneticResampler6D.hpp"

// ---------------------------------------------------------------------------
// WAV import: PCM 8/16/24/32-bit or IEEE float 32-bit. Mixed to mono, optionally
// linearly resampled to targetRate. Returns false on any malformed input.
// ---------------------------------------------------------------------------
struct BreakAudioIo {
    struct LoadedBreak {
        std::vector<float> monoSamples;
        float sampleRate = 0.0f;
    };
    static bool parseWavBytes(const std::uint8_t* data, std::size_t size,
                              float targetRate, LoadedBreak& out);
};

namespace breakio_detail {

inline std::uint32_t rd32(const std::uint8_t* p) noexcept {
    return std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) |
           (std::uint32_t(p[2]) << 16) | (std::uint32_t(p[3]) << 24);
}
inline std::uint16_t rd16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}

inline float decodeSample(const std::uint8_t* p, std::uint16_t fmt, std::uint16_t bits) noexcept {
    if (fmt == 3) {
        float f = 0.0f;
        std::memcpy(&f, p, sizeof f);
        return f;
    }
    switch (bits) {
        case 8:  return (static_cast<float>(p[0]) - 128.0f) / 128.0f;
        case 16: return static_cast<float>(static_cast<std::int16_t>(rd16(p))) / 32768.0f;
        case 24: {
            const auto v = static_cast<std::int32_t>(
                std::uint32_t(p[0]) << 8 | std::uint32_t(p[1]) << 16 | std::uint32_t(p[2]) << 24);
            return static_cast<float>(v) / 2147483648.0f;
        }
        default: return static_cast<float>(static_cast<std::int32_t>(rd32(p))) / 2147483648.0f;
    }
}

}  // namespace breakio_detail

inline bool BreakAudioIo::parseWavBytes(const std::uint8_t* data, std::size_t size,
                                        float targetRate, LoadedBreak& out) {
    using namespace breakio_detail;
    if (!data || size < 12 || std::memcmp(data, "RIFF", 4) != 0 ||
        std::memcmp(data + 8, "WAVE", 4) != 0)
        return false;

    std::uint16_t fmt = 0, ch = 0, bits = 0;
    std::uint32_t sr = 0;
    bool haveFmt = false;
    const std::uint8_t* pcm = nullptr;
    std::size_t pcmLen = 0;

    std::size_t pos = 12;
    while (pos + 8 <= size) {
        const std::uint8_t* id = data + pos;
        const std::uint32_t sz = rd32(data + pos + 4);
        const std::uint8_t* body = data + pos + 8;
        const std::size_t len = std::min<std::size_t>(sz, size - (pos + 8));

        if (std::memcmp(id, "fmt ", 4) == 0 && len >= 16) {
            fmt = rd16(body);
            ch = rd16(body + 2);
            sr = rd32(body + 4);
            bits = rd16(body + 14);
            if (fmt == 0xFFFE && len >= 26) fmt = rd16(body + 24);   // WAVE_FORMAT_EXTENSIBLE
            haveFmt = true;
        } else if (std::memcmp(id, "data", 4) == 0) {
            pcm = body;
            pcmLen = len;
        }
        const std::size_t next = pos + 8 + std::size_t(sz) + (sz & 1u);   // chunks are word-aligned
        if (next <= pos) break;
        pos = next;
    }

    if (!haveFmt || !pcm || ch == 0 || sr == 0) return false;
    const bool okPcm = (fmt == 1 && (bits == 8 || bits == 16 || bits == 24 || bits == 32));
    const bool okFloat = (fmt == 3 && bits == 32);
    if (!okPcm && !okFloat) return false;

    const std::size_t bps = bits / 8;
    const std::size_t frameBytes = bps * ch;
    const std::size_t frames = pcmLen / frameBytes;
    if (frames == 0) return false;

    std::vector<float> mono(frames, 0.0f);
    const float inv = 1.0f / static_cast<float>(ch);
    for (std::size_t f = 0; f < frames; ++f)
        for (std::size_t c = 0; c < ch; ++c)
            mono[f] += decodeSample(pcm + f * frameBytes + c * bps, fmt, bits) * inv;

    if (targetRate > 0.0f && std::fabs(targetRate - static_cast<float>(sr)) > 0.5f) {
        const double ratio = targetRate / static_cast<double>(sr);
        const std::size_t outN = std::max<std::size_t>(1, static_cast<std::size_t>(std::floor(frames * ratio)));
        std::vector<float> rs(outN);
        for (std::size_t i = 0; i < outN; ++i) {
            const double srcPos = static_cast<double>(i) / ratio;
            const std::size_t i0 = std::min<std::size_t>(static_cast<std::size_t>(srcPos), frames - 1);
            const std::size_t i1 = std::min<std::size_t>(i0 + 1, frames - 1);
            const float t = static_cast<float>(srcPos - static_cast<double>(i0));
            rs[i] = mono[i0] + (mono[i1] - mono[i0]) * t;
        }
        out.monoSamples = std::move(rs);
        out.sampleRate = targetRate;
    } else {
        out.monoSamples = std::move(mono);
        out.sampleRate = static_cast<float>(sr);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Sample-counted phasor: the single clock for control timing on Android.
// Time is frames / sampleRate accumulated in integer frames, so it does not drift the way
// a per-callback float division does. Only the audio thread calls advance().
// ---------------------------------------------------------------------------
class Phasor {
public:
    explicit Phasor(double sampleRate = 48000.0) noexcept : sr_(sampleRate) {}

    void setSampleRate(double sr) noexcept { if (sr > 8000.0) sr_ = sr; }

    // Advances by one block. Returns the block's duration in seconds.
    double advance(std::size_t frames) noexcept {
        const std::uint64_t before = frames_;
        frames_ += frames;
        return static_cast<double>(frames_ - before) / sr_;
    }

    // Elapsed seconds since the stream started (exact, from the frame counter).
    double seconds() const noexcept { return static_cast<double>(frames_) / sr_; }

    // Fractional position in [0,1) of a repeating cycle of cycleHz (e.g. a bar LFO).
    double phase(double cycleHz) const noexcept {
        const double p = std::fmod(seconds() * cycleHz, 1.0);
        return p < 0.0 ? p + 1.0 : p;
    }

    void reset() noexcept { frames_ = 0; }

private:
    double sr_;
    std::uint64_t frames_ = 0;
};

// ---------------------------------------------------------------------------
class BreakResampler {
public:
    struct SensorFrame { float x = 0.0f, y = 0.0f, z = 1.0f; };

    // Field order matches the 16 telemetry slots read by the Kotlin screen (see pack()).
    struct Telemetry {
        float state[6] {};        // slots 0..5: mx my mz vx vy vz
        float activeSlice = 0;    // 6
        float totalSlices = 0;    // 7
        float ratchetDivisor = 1; // 8
        float playheadNorm = 0;   // 9  position inside the current slice, 0..1
        float playbackSpeed = 1;  // 10 signed
        float ringModMix = 0;     // 11
        float crushAmount = 0;    // 12
        float currentStep = 0;    // 13
        float stepsPerBar = 14;   // 14
        float flags = 0;          // 15 bit0 = odd-meter accent, bit1 = ghost jump
        // Extra values for the native side only (not part of the 16-slot layout)
        float mod[6] {};
        float peak = 0.0f;
        float sliceNorm = 0.0f;
        float speed = 1.0f;
        float ghost = 0.0f;
    };

    void packTelemetry(float out[16]) const noexcept {
        for (int i = 0; i < 6; ++i) out[i] = telemetry_.state[i];
        out[6] = telemetry_.activeSlice;
        out[7] = telemetry_.totalSlices;
        out[8] = telemetry_.ratchetDivisor;
        out[9] = telemetry_.playheadNorm;
        out[10] = telemetry_.playbackSpeed;
        out[11] = telemetry_.ringModMix;
        out[12] = telemetry_.crushAmount;
        out[13] = telemetry_.currentStep;
        out[14] = telemetry_.stepsPerBar;
        out[15] = telemetry_.flags;
    }

    explicit BreakResampler(float sampleRate = 48000.0f) : sr_(sampleRate), core_(sampleRate) {}

    float getSampleRate() const noexcept { return sr_; }
    void setSampleRate(float sr) {
        if (sr > 8000.0f) { sr_ = sr; core_.setSampleRate(sr); phasor_.setSampleRate(sr); }
    }
    double elapsedSeconds() const noexcept { return phasor_.seconds(); }

    // ---- control thread (caller holds the engine lock) ----
    void loadBreak(const float* samples, std::size_t count, float sensitivity) {
        src_.assign(samples, samples + count);
        core_.loadBufferAndSlices(src_.data(), src_.size(), {});
        core_.setEvenSliceGrid(sliceCount_);
        engine_.setVelocityScale(0.08f * std::clamp(sensitivity, 0.0f, 4.0f));
    }
    void setSliceCount(std::size_t n) {
        sliceCount_ = std::max<std::size_t>(1, n);
        core_.setEvenSliceGrid(sliceCount_);
    }
    void setSmoothing(float s) { smoothing_ = std::clamp(s, 0.01f, 1.0f); }
    // setSynthEnabled is stored only. Its behaviour is defined by the app.
    void setSynthEnabled(bool on) { synthEnabled_ = on; }
    // 0 = 7/4, 1 = 5/4, 2 = 11/8, 3 = 4/4. Sets the step count and the bar length.
    void setMeter(int index) { meter_ = std::clamp(index, 0, 3); }
    void setTempoBpm(float bpm) { tempoBpm_ = std::clamp(bpm, 40.0f, 240.0f); }
    bool synthEnabled() const noexcept { return synthEnabled_; }
    int meter() const noexcept { return meter_; }
    float tempoBpm() const noexcept { return tempoBpm_; }

    std::vector<float> getWaveformPeaks(std::size_t bins) const {
        std::vector<float> peaks(bins, 0.0f);
        const std::size_t n = src_.size();
        if (bins == 0 || n == 0) return peaks;
        for (std::size_t b = 0; b < bins; ++b) {
            const std::size_t begin = b * n / bins;
            const std::size_t end = std::max(begin + 1, (b + 1) * n / bins);
            float m = 0.0f;
            for (std::size_t i = begin; i < end && i < n; ++i) m = std::max(m, std::fabs(src_[i]));
            peaks[b] = m;
        }
        return peaks;
    }

    std::vector<float> getNormalizedSliceStarts() const {
        std::vector<float> starts;
        const std::size_t n = src_.size();
        if (n == 0) return starts;
        const std::size_t len = n / sliceCount_;
        starts.reserve(sliceCount_);
        for (std::size_t i = 0; i < sliceCount_; ++i)
            starts.push_back(static_cast<float>(i * len) / static_cast<float>(n));
        return starts;
    }

    // ---- audio thread (caller holds the engine lock) ----
    // Does not allocate. Control rate = one call per audio callback.
    void processBlock(float* out, std::size_t frames, const SensorFrame& s, bool chaos) noexcept {
        if (frames == 0) return;
        const double dt = phasor_.advance(frames);   // exact block duration from the phasor

        float vx = s.x, vy = s.y, vz = s.z;
        if (chaos) stepRossler(static_cast<float>(dt * 2.0), vx, vy, vz);

        engine_.pushSensorVector(vx, vy, vz, static_cast<float>(dt));
        const ResamplerParams p = engine_.processControlBlock(static_cast<int>(sliceCount_), smoothing_);
        core_.processBlock(out, frames, p);

        float peak = 0.0f;
        for (std::size_t i = 0; i < frames; ++i) peak = std::max(peak, std::fabs(out[i]));

        const auto& st = engine_.state();
        const auto& md = engine_.modulation();
        for (int i = 0; i < 6; ++i) {
            telemetry_.state[i] = st[static_cast<std::size_t>(i)];
            telemetry_.mod[i] = md[static_cast<std::size_t>(i)];
        }
        // Bar clock: step index inside the bar from the phasor, at the selected meter
        const MeterSpec& m = kMeters[meter_];
        const double barHz = tempoBpm_ / (60.0 * m.beats);
        const int step = std::min(static_cast<int>(phasor_.phase(barHz) * m.steps), m.steps - 1);
        const bool accent = (m.steps == 14 && (step == 0 || step == 6 || step == 10));  // 7/4 = 3+2+2

        telemetry_.peak = peak;
        telemetry_.sliceNorm = sliceCount_ > 1
            ? static_cast<float>(p.sliceIndex) / static_cast<float>(sliceCount_ - 1) : 0.0f;
        telemetry_.speed = p.playbackSpeed;
        telemetry_.ghost = p.triggerGhostJump ? 1.0f : 0.0f;
        telemetry_.activeSlice = static_cast<float>(p.sliceIndex);
        telemetry_.totalSlices = static_cast<float>(core_.numSlices());
        telemetry_.ratchetDivisor = static_cast<float>(p.ratchetDivisor);
        telemetry_.playheadNorm = core_.playheadNorm();
        telemetry_.ringModMix = p.combFeedback;     // comb feedback drives the ring-mod readout
        telemetry_.crushAmount = p.crushAmount;
        telemetry_.currentStep = static_cast<float>(step);
        telemetry_.stepsPerBar = static_cast<float>(m.steps);
        telemetry_.flags = (accent ? 1.0f : 0.0f) + (p.triggerGhostJump ? 2.0f : 0.0f);
    }

    const Telemetry& telemetry() const noexcept { return telemetry_; }

    struct MeterSpec { int steps; float beats; };   // steps per bar, quarter-note beats per bar
    static constexpr MeterSpec kMeters[4] = {{14, 7.0f}, {10, 5.0f}, {11, 5.5f}, {16, 4.0f}};

private:
    // Rössler attractor, Euler-stepped with h <= 0.005. Output is a direction;
    // pushSensorVector normalises it.
    void stepRossler(float simAdvance, float& ox, float& oy, float& oz) noexcept {
        constexpr double a = 0.2, b = 0.2, c = 5.7;
        const int n = std::max(1, static_cast<int>(std::ceil(simAdvance / 0.005f)));
        const double hh = static_cast<double>(simAdvance) / n;
        for (int k = 0; k < n; ++k) {
            const double dx = -ry_ - rz_, dy = rx_ + a * ry_, dz = b + rz_ * (rx_ - c);
            rx_ += hh * dx; ry_ += hh * dy; rz_ += hh * dz;
        }
        if (!std::isfinite(rx_ + ry_ + rz_)) { rx_ = 0.1; ry_ = 0.0; rz_ = 0.1; }
        ox = static_cast<float>(rx_);
        oy = static_cast<float>(ry_);
        oz = static_cast<float>(rz_);
    }

    float sr_;
    float smoothing_ = 0.15f;
    float tempoBpm_ = 120.0f;
    bool synthEnabled_ = false;
    int meter_ = 0;
    std::size_t sliceCount_ = 16;
    double rx_ = 0.1, ry_ = 0.0, rz_ = 0.1;

    std::vector<float> src_;               // copy of the loaded break, for display
    BreakcoreResamplerCore core_;
    Geomagnetic6DEngine engine_;
    Phasor phasor_;
    Telemetry telemetry_;
};
