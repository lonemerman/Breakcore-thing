#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>
#include <cstdint>
#include <vector>

// Built-in default break: one bar at 170 BPM, 16 sixteenths with kick, snare and hat.
// Generated at 48 kHz. Not resampled to the device rate, so on a 44.1 kHz device it plays
// about 9% fast. The app only reads monoSamples, so you can replace this type with your own.
struct Synth74 {
    std::vector<float> monoSamples;
};

namespace synth74_detail {

constexpr double kPi = 3.14159265358979323846;

inline Synth74 makeDrumBreak(int sr) {
    const std::size_t sliceLen = static_cast<std::size_t>(std::lround(sr * 60.0 / 170.0 / 4.0));
    std::vector<float> buf(sliceLen * 16, 0.0f);
    std::uint32_t seed = 0xC0FFEEu;
    auto noise = [&seed]() {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<float>(seed >> 8) * (1.0f / 8388608.0f) - 1.0f;
    };
    auto hit = [&](std::size_t at, int kind) {
        const std::size_t len = static_cast<std::size_t>(sr * (kind == 0 ? 0.35 : kind == 1 ? 0.25 : 0.06));
        double ph = 0.0;
        float prev = 0.0f;
        for (std::size_t n = 0; n < len && at + n < buf.size(); ++n) {
            const double t = static_cast<double>(n) / sr;
            float v = 0.0f;
            if (kind == 0) {                       // kick: falling sine
                const double f = 40.0 + 90.0 * std::exp(-t * 25.0);
                ph += 2.0 * kPi * f / sr;
                v = static_cast<float>(std::sin(ph) * std::exp(-t * 9.0) * 0.9);
            } else if (kind == 1) {                // snare: noise plus 190 Hz body
                v = static_cast<float>((noise() * 0.35 + std::sin(2.0 * kPi * 190.0 * t) * 0.5)
                                       * std::exp(-t * 28.0) * 0.7);
            } else {                               // hat: differentiated noise
                const float z = noise();
                v = static_cast<float>((z - prev) * std::exp(-t * 70.0) * 0.25);
                prev = z;
            }
            buf[at + n] += v;
        }
    };
    for (int i = 0; i < 16; ++i) {
        const std::size_t at = static_cast<std::size_t>(i) * sliceLen;
        if (i == 0 || i == 6 || i == 10) hit(at, 0);
        if (i == 4 || i == 12) hit(at, 1);
        if (i % 2 == 1 || i == 14) hit(at, 2);
    }
    float pk = 0.0f;
    for (float v : buf) pk = std::max(pk, std::fabs(v));
    if (pk > 0.0f)
        for (float& v : buf) v *= 0.9f / pk;
    return Synth74{std::move(buf)};
}

}  // namespace synth74_detail

inline const Synth74 synth74 = synth74_detail::makeDrumBreak(48000);
