// GeomagneticResampler6D.hpp
// Control-rate engine: sensor / attractor vector -> smoothed 6D state -> DSP parameters.
// Zero heap allocations. Call processControlBlock once per audio block, never per sample.
#pragma once
#include <array>
#include <cmath>
#include <algorithm>
#include <cstddef>

struct ResamplerParams {
    int   sliceIndex       = 0;     // target slice, 0 .. totalSlices-1
    int   ratchetDivisor   = 1;     // 1, 2, 4, 8, 16 or 32
    float playbackSpeed    = 1.0f;  // signed: negative = reverse
    float crushAmount      = 0.0f;  // 0 (clean) .. 1 (heavy decimation)
    float combFeedback     = 0.0f;  // 0 .. 0.94
    bool  triggerGhostJump = false; // level; the audio core edge-detects it
};

class Geomagnetic6DEngine {
public:
    static constexpr std::size_t DIMS = 6;
    using Vec6 = std::array<float, DIMS>;
    using Mat6 = std::array<Vec6, DIMS>;

    Geomagnetic6DEngine() {
        // State columns: [mx, my, mz, vx, vy, vz]. Rows are DSP targets.
        // Rows 0-4 are coordinate axes, so they are orthonormal.
        // Row 5 is a cross-coupled unit vector (length 1). It is NOT orthogonal to
        // rows 0 and 1 by design: that coupling is what makes the chaos target wander.
        projection_ = {{
            {1.0f,     0.0f,     0.0f, 0.0f, 0.0f, 0.0f},  // 0 Slice index
            {0.0f,     1.0f,     0.0f, 0.0f, 0.0f, 0.0f},  // 1 Ratchet divisor
            {0.0f,     0.0f,     1.0f, 0.0f, 0.0f, 0.0f},  // 2 Reverse / pitch
            {0.0f,     0.0f,     0.0f, 1.0f, 0.0f, 0.0f},  // 3 Bit / SR crush
            {0.0f,     0.0f,     0.0f, 0.0f, 1.0f, 0.0f},  // 4 Comb resonator
            {0.3527f, -0.3527f, 0.0f, 0.0f, 0.0f, 0.8667f}  // 5 Chaos cross (unit length)
        }};
    }

    // Feed from a sensor thread (or the attractor). Lock-free handoff is the caller's job.
    void pushSensorVector(float mx, float my, float mz, float dtSeconds) noexcept {
        const float mag = std::sqrt(mx * mx + my * my + mz * mz);
        if (mag > 1e-6f) { mx /= mag; my /= mag; mz /= mag; }   // stay on the unit sphere

        const float invDt = (dtSeconds > 1e-5f) ? (1.0f / dtSeconds) : 60.0f;
        const float vx = std::clamp((mx - prevPos_[0]) * invDt * velocityScale_, -1.0f, 1.0f);
        const float vy = std::clamp((my - prevPos_[1]) * invDt * velocityScale_, -1.0f, 1.0f);
        const float vz = std::clamp((mz - prevPos_[2]) * invDt * velocityScale_, -1.0f, 1.0f);

        prevPos_    = {mx, my, mz};
        targetState_ = {mx, my, mz, vx, vy, vz};
    }

    // Once per audio block.
    ResamplerParams processControlBlock(int totalSlices, float smoothingCoeff = 0.15f) noexcept {
        // 1. One-pole slew on the 6D state (prevents zipper noise on the parameters)
        for (std::size_t i = 0; i < DIMS; ++i)
            currentState_[i] += smoothingCoeff * (targetState_[i] - currentState_[i]);

        // 2. Dot-product projection onto the six DSP channels
        for (std::size_t row = 0; row < DIMS; ++row) {
            float sum = 0.0f;
            for (std::size_t col = 0; col < DIMS; ++col)
                sum += projection_[row][col] * currentState_[col];
            mod_[row] = std::clamp(sum, -1.0f, 1.0f);
        }

        // 3. Map and quantise to resampler parameters
        ResamplerParams out;

        const float normSlice = (mod_[0] + 1.0f) * 0.5f;
        out.sliceIndex = std::clamp(static_cast<int>(normSlice * totalSlices), 0,
                                    std::max(0, totalSlices - 1));

        const float normRatchet = (mod_[1] + 1.0f) * 0.5f;
        const int ratchetStep = std::clamp(static_cast<int>(normRatchet * 5.99f), 0, 5);
        out.ratchetDivisor = 1 << ratchetStep;

        // Reverse when the axis is below -0.25. Speed magnitude rises with |mod| up to x1.414 (+6 st).
        const float speedMag = std::exp2(std::abs(mod_[2]) * 0.5f);
        out.playbackSpeed = (mod_[2] < -0.25f) ? -speedMag : speedMag;

        // Dead-zoned so the idle state is clean
        out.crushAmount  = std::max(0.0f, std::abs(mod_[3]) - 0.15f) / 0.85f;
        out.combFeedback = std::min(0.94f, std::max(0.0f, std::abs(mod_[4]) - 0.15f));

        out.triggerGhostJump = (std::abs(mod_[5]) > 0.72f);
        return out;
    }

    // Rotate two projection rows in their shared plane. Orthonormal rows stay orthonormal.
    void rotateBasisPlane(std::size_t rowA, std::size_t rowB, float angleRadians) noexcept {
        if (rowA >= DIMS || rowB >= DIMS || rowA == rowB) return;
        const float c = std::cos(angleRadians);
        const float s = std::sin(angleRadians);
        for (std::size_t col = 0; col < DIMS; ++col) {
            const float a = projection_[rowA][col];
            const float b = projection_[rowB][col];
            projection_[rowA][col] = c * a - s * b;
            projection_[rowB][col] = s * a + c * b;
        }
    }

    void setVelocityScale(float s) noexcept { velocityScale_ = s; }
    const Vec6& state()      const noexcept { return currentState_; }
    const Vec6& modulation() const noexcept { return mod_; }

private:
    std::array<float, 3> prevPos_{0.0f, 0.0f, 1.0f};
    Vec6 targetState_{0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f};
    Vec6 currentState_{0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f};
    Vec6 mod_{};
    Mat6 projection_{};
    float velocityScale_ = 0.08f;   // tune to sensor polling rate
};
