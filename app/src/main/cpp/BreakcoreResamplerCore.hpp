// BreakcoreResamplerCore.hpp
// Audio-rate spliced-loop resampler driven by ResamplerParams.
//
// Real-time contract:
//   processBlock()                       no allocation, no locks, no I/O
//   loadBufferAndSlices()/setEvenSliceGrid()  allocate. Call before the stream starts,
//                                         or build a new core off-thread and swap it in.
#pragma once
#include <vector>
#include <array>
#include <cmath>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include "GeomagneticResampler6D.hpp"

struct SliceMarker {
    std::size_t startSample   = 0;
    std::size_t lengthSamples = 0;
};

class BreakcoreResamplerCore {
public:
    static constexpr std::size_t MAX_COMB_SAMPLES = 4096;  // lowest comb ~11.7 Hz at 48 kHz
    static constexpr std::size_t XFADE_SAMPLES    = 64;    // anti-click crossfade length

    explicit BreakcoreResamplerCore(float sampleRate = 48000.0f) noexcept
        : sampleRate_(sampleRate) {}

    void setSampleRate(float sr) noexcept { sampleRate_ = (sr > 8000.0f) ? sr : 48000.0f; }

    void loadBufferAndSlices(const float* monoData, std::size_t numSamples,
                             const std::vector<SliceMarker>& slices) {
        audioBuffer_.assign(monoData, monoData + numSamples);
        slices_ = slices;
        resetState();
    }

    // Divide the loaded buffer into `count` equal slices.
    void setEvenSliceGrid(std::size_t count) {
        slices_.clear();
        if (count > 0 && !audioBuffer_.empty()) {
            const std::size_t len = audioBuffer_.size() / count;
            for (std::size_t i = 0; i < count; ++i)
                slices_.push_back({i * len, len});
        }
        resetState();
    }

    std::size_t numSlices() const noexcept { return slices_.size(); }

    // Playhead position inside the current (sub-)loop, 0..1. 0 when nothing is playing.
    float playheadNorm() const noexcept {
        if (!activeVoice_.active) return 0.0f;
        return static_cast<float>(std::clamp(activeVoice_.pos / subLoopLength(activeVoice_), 0.0, 1.0));
    }

    void resetState() noexcept {
        activeVoice_        = {};
        fadingVoice_        = {};
        crossfadeRemaining_ = 0;
        lastSliceIndex_     = -1;
        prevGhostTrigger_   = false;
        crushHoldSample_    = 0.0f;
        crushPhase_         = 0.0f;
        combLp_             = 0.0f;
        combWritePos_       = 0;
        combBuffer_.fill(0.0f);
        rngState_           = 0x12345678u;
    }

    // Real-time audio callback.
    void processBlock(float* out, std::size_t numFrames, const ResamplerParams& p) noexcept {
        if (audioBuffer_.empty() || slices_.empty()) {
            std::fill_n(out, numFrames, 0.0f);
            return;
        }
        const int sliceCount = static_cast<int>(slices_.size());

        // 1. Slice selection and ghost-jump edge detection
        int targetSlice = std::clamp(p.sliceIndex, 0, sliceCount - 1);
        const bool ghostEdge = p.triggerGhostJump && !prevGhostTrigger_;
        prevGhostTrigger_ = p.triggerGhostJump;
        if (ghostEdge && sliceCount > 1)
            targetSlice = static_cast<int>(fastRand() % static_cast<std::uint32_t>(sliceCount));

        // 2. Block-constant voice settings
        const int   divisor   = std::max(1, p.ratchetDivisor);
        const float magnitude = std::max(std::fabs(p.playbackSpeed), 0.01f);
        const float speed     = (p.playbackSpeed < 0.0f) ? -magnitude : magnitude;
        const float crush     = std::clamp(p.crushAmount, 0.0f, 1.0f);
        const float combFb    = std::clamp(p.combFeedback, 0.0f, 0.94f);

        activeVoice_.rate    = speed;
        activeVoice_.divisor = divisor;

        if (targetSlice != lastSliceIndex_ || ghostEdge) {
            triggerSliceJump(targetSlice);
            lastSliceIndex_ = targetSlice;
        }

        // Sample-rate step: 1.0 (clean) down to 0.04 (~1.9 kHz at 48 kHz)
        const float crushStep   = 1.0f - crush * 0.96f;
        // Bit steps: 2^16 (clean) down to 2^3 (coarse)
        const float bitSteps    = std::exp2(16.0f - crush * 13.0f);
        const float invBitSteps = 1.0f / bitSteps;
        // Comb length tracks the ratchet divisor for pitched stutters
        const std::size_t combDelay = std::clamp<std::size_t>(
            static_cast<std::size_t>(sampleRate_ / (110.0f * (1.0f + divisor * 0.125f))),
            16, MAX_COMB_SAMPLES - 1);

        // 3. Inner sample loop
        for (std::size_t i = 0; i < numFrames; ++i) {
            float s = readVoice(activeVoice_);

            // Advance the active voice. On a ratchet wrap, first snapshot the outgoing
            // voice past the loop point so the fade-out continues real audio (no click).
            const double subLen = subLoopLength(activeVoice_);
            double next = activeVoice_.pos + activeVoice_.rate;
            if (next >= subLen || next < 0.0) {
                if (crossfadeRemaining_ == 0) {
                    fadingVoice_        = activeVoice_;
                    fadingVoice_.pos    = next;
                    crossfadeRemaining_ = XFADE_SAMPLES;
                }
                next = std::fmod(next, subLen);
                if (next < 0.0) next += subLen;
            }
            activeVoice_.pos = next;

            // Crossfade: outgoing voice weight f falls 1 -> 0, incoming rises 0 -> 1
            if (crossfadeRemaining_ > 0) {
                const float f   = static_cast<float>(crossfadeRemaining_) / static_cast<float>(XFADE_SAMPLES);
                const float old = readVoice(fadingVoice_);
                s = s * (1.0f - f) + old * f;
                fadingVoice_.pos += fadingVoice_.rate;
                --crossfadeRemaining_;
            }

            // Sample-and-hold decimator + bit crusher, wet/dry by crushAmount
            crushPhase_ += crushStep;
            if (crushPhase_ >= 1.0f) {
                crushPhase_ -= 1.0f;
                crushHoldSample_ = std::round(s * bitSteps) * invBitSteps;
            }
            s += (crushHoldSample_ - s) * crush;

            // Damped feedback comb (metallic ringing). Output is hard-limited below.
            const std::size_t readPos =
                (combWritePos_ + MAX_COMB_SAMPLES - combDelay) % MAX_COMB_SAMPLES;
            combLp_ += 0.45f * (combBuffer_[readPos] - combLp_);
            const float y = s + combFb * combLp_;
            combBuffer_[combWritePos_] = y;
            combWritePos_ = (combWritePos_ + 1) % MAX_COMB_SAMPLES;

            out[i] = std::clamp(y, -1.0f, 1.0f);
        }
    }

private:
    struct Voice {
        std::size_t start   = 0;
        std::size_t length  = 1;
        double      pos     = 0.0;   // offset inside the (sub-)loop, in source samples
        float       rate    = 1.0f;  // signed source samples per output sample
        int         divisor = 1;     // ratchet: loop only the head 1/divisor of the slice
        bool        active  = false;
    };

    static double subLoopLength(const Voice& v) noexcept {
        return std::max(1.0, static_cast<double>(v.length) /
                             static_cast<double>(std::max(1, v.divisor)));
    }

    float readVoice(const Voice& v) const noexcept {
        if (!v.active) return 0.0f;
        return readAt(static_cast<double>(v.start) + v.pos);
    }

    // 4-point, 3rd-order Hermite interpolation. Taps are clamped to the buffer.
    float readAt(double pos) const noexcept {
        const long long last = static_cast<long long>(audioBuffer_.size()) - 1;
        const long long i    = static_cast<long long>(std::floor(pos));
        const float     f    = static_cast<float>(pos - static_cast<double>(i));
        auto tap = [&](long long k) {
            return audioBuffer_[static_cast<std::size_t>(std::clamp(k, 0LL, last))];
        };
        const float x0 = tap(i - 1), x1 = tap(i), x2 = tap(i + 1), x3 = tap(i + 2);
        const float c1 = 0.5f * (x2 - x0);
        const float c2 = x0 - 2.5f * x1 + 2.0f * x2 - 0.5f * x3;
        const float c3 = 0.5f * (x3 - x0) + 1.5f * (x1 - x2);
        return ((c3 * f + c2) * f + c1) * f + x1;
    }

    void triggerSliceJump(int slice) noexcept {
        if (activeVoice_.active) {                 // crossfade out what is sounding now
            fadingVoice_        = activeVoice_;
            crossfadeRemaining_ = XFADE_SAMPLES;
        }
        const SliceMarker& m = slices_[static_cast<std::size_t>(slice)];
        activeVoice_.start  = m.startSample;
        activeVoice_.length = std::max<std::size_t>(1, m.lengthSamples);
        // Reverse starts from the end of the micro-loop, forward from its head
        activeVoice_.pos    = (activeVoice_.rate < 0.0f) ? subLoopLength(activeVoice_) - 1.0 : 0.0;
        activeVoice_.active = true;
    }

    // xorshift32, allocation-free
    std::uint32_t fastRand() noexcept {
        std::uint32_t x = rngState_;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        rngState_ = x;
        return x;
    }

    float                   sampleRate_ = 48000.0f;
    std::vector<float>      audioBuffer_;
    std::vector<SliceMarker> slices_;
    Voice                   activeVoice_{};
    Voice                   fadingVoice_{};
    std::size_t             crossfadeRemaining_ = 0;
    int                     lastSliceIndex_     = -1;
    bool                    prevGhostTrigger_   = false;
    float                   crushHoldSample_    = 0.0f;
    float                   crushPhase_         = 0.0f;
    float                   combLp_             = 0.0f;
    std::array<float, MAX_COMB_SAMPLES> combBuffer_{};
    std::size_t             combWritePos_      = 0;
    std::uint32_t           rngState_          = 0x12345678u;
};
