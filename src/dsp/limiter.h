#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>
#include "dsp_util.h"

namespace sso::dsp {

// Brickwall peak limiter with lookahead. A short delay line lets the limiter
// start reducing gain *before* a loud transient (gunshot / flashbang / vehicle)
// reaches the output, so peaks never exceed the ceiling and never clip.
//
// Gain is derived from the maximum |sample| over the lookahead window (tracked
// in O(1) amortized time via a monotonic deque) and applied identically to L
// and R (equal gain + equal delay => no smearing of directional cues).
struct Limiter {
    float ceilingLin = 0.89125094f; // -1 dBFS
    float release = 0.0f;
    float gain = 1.0f;              // current applied gain

    std::vector<float> bufL;
    std::vector<float> bufR;
    std::size_t pos = 0;
    std::size_t lookWindow = 0;

    // Monotonic decreasing deque over the sliding lookahead window (ring-backed,
    // zero allocations during process()).
    std::vector<uint64_t> dqIdx;
    std::vector<float> dqVal;
    std::size_t dqHead = 0;
    std::size_t dqTail = 0;
    std::size_t dqCap = 0;
    uint64_t sampleCount = 0;

    void configure(float fs, float ceilingDb, float lookaheadMs, float releaseMs) {
        ceilingLin = dbToLin(ceilingDb);
        release = msToCoeff(releaseMs, fs);

        std::size_t look = static_cast<std::size_t>(lookaheadMs * 0.001f * fs) + 1;
        if (look < 1) look = 1;
        const std::size_t neededSize = look + 1;

        // Avoid reallocating/zeroing the delay line when only ceiling or release
        // changes during live knob drags.
        if (bufL.size() != neededSize) {
            lookWindow = neededSize;
            bufL.assign(neededSize, 0.0f);
            bufR.assign(neededSize, 0.0f);
            pos = 0;
            gain = 1.0f;

            dqCap = neededSize + 1;
            dqIdx.assign(dqCap, 0);
            dqVal.assign(dqCap, 0.0f);
            dqHead = 0;
            dqTail = 0;
            sampleCount = 0;
        }
    }

    void process(float* io, std::size_t frames) {
        if (bufL.empty()) return;   // not configured -> passthrough

        const std::size_t size = bufL.size();
        for (std::size_t i = 0; i < frames; ++i) {
            const float l = io[2 * i];
            const float r = io[2 * i + 1];

            bufL[pos] = l;
            bufR[pos] = r;
            const float peak = std::max(std::fabs(l), std::fabs(r));

            const uint64_t curIdx = sampleCount++;

            // Drop expired entries from front of deque.
            while (dqHead != dqTail && (dqIdx[dqHead] + lookWindow) <= curIdx) {
                dqHead = (dqHead + 1) % dqCap;
            }
            // Maintain monotonic decreasing order from front to back.
            while (dqHead != dqTail) {
                const std::size_t back = (dqTail + dqCap - 1) % dqCap;
                if (dqVal[back] <= peak) {
                    dqTail = back;
                } else {
                    break;
                }
            }
            dqIdx[dqTail] = curIdx;
            dqVal[dqTail] = peak;
            dqTail = (dqTail + 1) % dqCap;

            const float m = dqVal[dqHead];

            const float target = (m > ceilingLin) ? ceilingLin / m : 1.0f;
            if (target < gain) {
                gain = target;                 // instantaneous attack (lookahead applied)
            } else {
                gain += release * (target - gain); // smooth release
            }

            const std::size_t out = (pos + 1) % size;
            io[2 * i] = bufL[out] * gain;
            io[2 * i + 1] = bufR[out] * gain;
            pos = out;
        }
    }
};

} // namespace sso::dsp
