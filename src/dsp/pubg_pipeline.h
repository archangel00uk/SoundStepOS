#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

#include "../config.h"
#include "biquad.h"
#include "downward_compressor.h"
#include "limiter.h"
#include "self_footstep_suppressor.h"
#include "transient_shaper.h"
#include "upward_compressor.h"

namespace sso::dsp {

// Live, lock-free control surface. Written by the UI thread, read by the DSP
// thread once per block. All flags are atomics so no lock is taken on the
// real-time path.
struct PipelineControl {
    std::atomic<bool> bypass{false};          // master on/off (true = passthrough)
    std::atomic<bool> enableEq{true};         // high-pass + footstep EQ
    std::atomic<bool> enableUpComp{true};
    std::atomic<bool> enableTransient{true};
    std::atomic<bool> enableSelfSuppress{true};
    std::atomic<bool> enableDownComp{true};
    std::atomic<bool> enableLimiter{true};
};

// Fixed-size per-channel linear filter bank: 2 cascaded 2nd-order Butterworth
// high-pass sections (4th order / 24 dB/oct) + 3 peaking EQ bands. Both
// channels share identical coefficients so inter-channel phase / ITD / HRTF
// cues are preserved.
struct ChannelFilterBank {
    static constexpr std::size_t kStageCount = 5;
    std::array<Biquad, kStageCount> stages{};

    void reset() {
        for (auto& b : stages) b.reset();
    }

    float process(float x) {
        for (auto& b : stages) x = b.process(x);
        return x;
    }
};

// Full PUBG-focused DSP pipeline. Processes interleaved float32 stereo
// buffers in place.
//
// Order:
//   1. Linear filter bank (HP 100 Hz + footstep emphasis EQ)
//   2. Upward compressor  (lift distant footsteps)
//   3. Transient shaper   (add attack punch)
//   4. Self-footstep suppressor (duck center-panned transients)
//   5. Downward compressor (tame loud gunshots)
//   6. Brickwall limiter  (gunshot ceiling, final stage)
//
class PubgPipeline {
public:
    void setControl(PipelineControl* ctl) { control_ = ctl; }

    // Full initialization (resets filter state). Call before threads start.
    void configure(const Config& cfg, float sampleRate) {
        left_.reset();
        right_.reset();
        updateCoefficients(cfg, sampleRate);
    }

    // Updates filter coefficients and dynamics parameters in place without
    // allocating or clearing filter/limiter state. Safe on the real-time thread.
    void updateCoefficients(const Config& cfg, float sampleRate) {
        const float fs = sampleRate;
        sampleRate_ = sampleRate;

        const Biquad hp = Biquad::highPass(fs, cfg.hpFreqHz, 0.70710678f);
        left_.stages[0].setCoefficients(hp);
        left_.stages[1].setCoefficients(hp);
        right_.stages[0].setCoefficients(hp);
        right_.stages[1].setCoefficients(hp);

        for (std::size_t i = 0; i < 3; ++i) {
            const auto& band = cfg.eqBands[i];
            const Biquad pk = Biquad::peaking(fs, band.freqHz, band.gainDb, band.q);
            left_.stages[2 + i].setCoefficients(pk);
            right_.stages[2 + i].setCoefficients(pk);
        }

        up_.configure(fs, cfg.upCompAttackMs, cfg.upCompReleaseMs,
                      cfg.upCompThresholdDb, cfg.upCompRatio, cfg.upCompMaxGainDb);
        trans_.configure(fs, cfg.transAttackMs, cfg.transReleaseMs,
                         cfg.transAmount, cfg.transSenseDb);
        self_.configure(fs, cfg.selfSuppressAttackMs, cfg.selfSuppressReleaseMs,
                        cfg.selfSuppressDepthDb, cfg.selfSuppressMonoRatio, cfg.transSenseDb);
        limiter_.configure(fs, cfg.limiterCeilingDb, cfg.limiterLookaheadMs, cfg.limiterReleaseMs);
        down_.configure(fs, cfg.gunshotReduceThresholdDb, cfg.gunshotReduceRatio,
                        cfg.gunshotReduceAmountDb, cfg.gunshotReduceAttackMs,
                        cfg.gunshotReduceReleaseMs);

        // Remember config-level enables for the runtime gating below.
        eqEnabled_ = true;
        upEnabled_ = cfg.upCompEnabled;
        transEnabled_ = cfg.transEnabled;
        selfEnabled_ = cfg.selfSuppressEnabled;
        downEnabled_ = true;
        limiterEnabled_ = true;
    }

    // Publish a new Config from the UI thread using a wait-free seqlock so the
    // real-time DSP thread never takes a mutex or allocates.
    void publish(const Config& cfg) {
        const uint32_t s = pendingSeq_.load(std::memory_order_relaxed);
        pendingSeq_.store(s + 1, std::memory_order_release); // odd = write in progress
        pending_ = cfg;
        pendingSeq_.store(s + 2, std::memory_order_release); // even = stable
    }

    void process(float* io, std::size_t frames) {
        if (control_ && control_->bypass.load(std::memory_order_relaxed)) return;

        const uint32_t seq1 = pendingSeq_.load(std::memory_order_acquire);
        if (seq1 != appliedSeq_ && (seq1 & 1u) == 0u) {
            const Config cfg = pending_;
            std::atomic_thread_fence(std::memory_order_acquire);
            const uint32_t seq2 = pendingSeq_.load(std::memory_order_relaxed);
            if (seq1 == seq2) {
                appliedSeq_ = seq1;
                updateCoefficients(cfg, sampleRate_);
            }
        }

        const bool eq = eqEnabled_ && (!control_ || control_->enableEq.load(std::memory_order_relaxed));
        const bool up = upEnabled_ && (!control_ || control_->enableUpComp.load(std::memory_order_relaxed));
        const bool tr = transEnabled_ && (!control_ || control_->enableTransient.load(std::memory_order_relaxed));
        const bool sf = selfEnabled_ && (!control_ || control_->enableSelfSuppress.load(std::memory_order_relaxed));
        const bool dn = downEnabled_ && (!control_ || control_->enableDownComp.load(std::memory_order_relaxed));
        const bool lm = limiterEnabled_ && (!control_ || control_->enableLimiter.load(std::memory_order_relaxed));

        if (eq) {
            for (std::size_t i = 0; i < frames; ++i) {
                io[2 * i] = left_.process(io[2 * i]);
                io[2 * i + 1] = right_.process(io[2 * i + 1]);
            }
        }
        if (up) up_.process(io, frames);
        if (tr) trans_.process(io, frames);
        if (sf) self_.process(io, frames);
        if (dn) down_.process(io, frames);   // gunshot reduce (loud signals only)
        if (lm) limiter_.process(io, frames);
    }

private:
    PipelineControl* control_ = nullptr;

    // Seqlock-protected single-writer (UI) -> single-reader (DSP) config slot.
    std::atomic<uint32_t> pendingSeq_{0};
    uint32_t appliedSeq_ = 0;
    Config pending_{};
    float sampleRate_ = 48000.0f;

    bool eqEnabled_ = true;
    bool upEnabled_ = true;
    bool transEnabled_ = true;
    bool selfEnabled_ = true;
    bool downEnabled_ = true;
    bool limiterEnabled_ = true;

    ChannelFilterBank left_;
    ChannelFilterBank right_;
    UpwardCompressor up_;
    TransientShaper trans_;
    SelfFootstepSuppressor self_;
    DownwardCompressor down_;
    Limiter limiter_;
};

} // namespace sso::dsp
