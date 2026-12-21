#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include "dsp_util.h"

namespace sso::dsp {

// Transient shaper: boosts the attack edge of short impulses (footstep
// impacts) using a fast/slow envelope follower. The gain is derived from the
// linked mono peak and applied identically to L/R, keeping directionality and
// phase coherence intact.
//
// Detection is ratio-based (fast envelope relative to the slow one) and gated
// by an absolute floor. Comparing the envelopes in dB makes the difference
// explode at very low levels, so the gain flipped between 1.0 and full boost
// every sample on quiet material -- audible as crackle/hash. The gain is also
// smoothed with the fast-envelope time constant so it can never step at audio
// rate.
struct TransientShaper {
    bool enabled = true;

    float fastC = 0.0f;   // fast envelope (attack)
    float slowC = 0.0f;   // slow envelope (release/body)
    float amountDb = 2.5f;
    float senseLin = 1.41f; // fast/slow envelope ratio that gives full boost

    float fastEnv = 0.0f;
    float slowEnv = 0.0f;
    float gain = 1.0f;      // smoothed transient gain applied to L/R

    void configure(float fs, float attackMs, float releaseMs,
                   float amountDb_, float senseDb_) {
        fastC = msToCoeff(attackMs, fs);
        slowC = msToCoeff(releaseMs, fs);
        amountDb = amountDb_;
        senseLin = dbToLin(std::max(0.1f, senseDb_));
    }

    void process(float* io, std::size_t frames) {
        if (!enabled) return;
        constexpr float kFloor = 1e-4f; // -80 dBFS: ignore noise-floor chatter
        for (std::size_t i = 0; i < frames; ++i) {
            const float l = io[2 * i];
            const float r = io[2 * i + 1];
            const float peak = std::max(std::fabs(l), std::fabs(r));

            fastEnv += fastC * (peak - fastEnv);
            slowEnv += slowC * (peak - slowEnv);

            float target = 1.0f;
            if (fastEnv > kFloor && slowEnv > kFloor) {
                const float rise = (fastEnv - slowEnv) / slowEnv; // >0 on an attack
                if (rise > 0.0f) {
                    const float strength = std::min(1.0f, rise / (senseLin - 1.0f));
                    target = dbToLin(amountDb * strength);
                }
            }
            gain += fastC * (target - gain);
            io[2 * i] = l * gain;
            io[2 * i + 1] = r * gain;
        }
    }
};

} // namespace sso::dsp
