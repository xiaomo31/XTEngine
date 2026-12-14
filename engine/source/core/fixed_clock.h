#pragma once

#include <algorithm>
#include <cstdint>

namespace engine {

// E1 (ENG-C-04): Deterministic Fixed-Timestep Accumulator with spiral-of-death clamping
class FixedClock {
public:
    explicit FixedClock(double fixedStepSec = 1.0 / 60.0, double maxFrameDtSec = 0.1,
                        uint32_t maxStepsPerFrame = 8) noexcept
        : fixedStep_(fixedStepSec > 1e-5 ? fixedStepSec : (1.0 / 60.0)),
          maxFrameDt_(maxFrameDtSec > fixedStep_ ? maxFrameDtSec : fixedStep_),
          maxStepsPerFrame_(std::max(1u, maxStepsPerFrame)) {}

    // Feeds raw frame dt, returns number of deterministic fixed steps to execute this frame
    uint32_t Advance(double rawDtSec) noexcept {
        const double clamped = std::clamp(rawDtSec, 0.0, maxFrameDt_);
        elapsedTime_ += clamped;
        accumulator_ += clamped;
        uint32_t steps = 0;
        while (accumulator_ >= fixedStep_ && steps < maxStepsPerFrame_) {
            accumulator_ -= fixedStep_;
            ++steps;
            ++totalFixedSteps_;
        }
        // Drop residual debt if we hit maxStepsPerFrame to guarantee no spiral of death
        if (steps == maxStepsPerFrame_ && accumulator_ > fixedStep_) {
            accumulator_ = 0.0;
        }
        return steps;
    }

    void Reset() noexcept {
        accumulator_ = 0.0;
        elapsedTime_ = 0.0;
        totalFixedSteps_ = 0;
    }

    double GetFixedStep() const noexcept { return fixedStep_; }
    float GetFixedStepF() const noexcept { return static_cast<float>(fixedStep_); }
    float GetInterpAlpha() const noexcept {
        return static_cast<float>(std::clamp(accumulator_ / fixedStep_, 0.0, 1.0));
    }
    double GetElapsedTime() const noexcept { return elapsedTime_; }
    uint64_t GetTotalFixedSteps() const noexcept { return totalFixedSteps_; }

private:
    double fixedStep_ = 1.0 / 60.0;
    double maxFrameDt_ = 0.1;
    uint32_t maxStepsPerFrame_ = 8;
    double accumulator_ = 0.0;
    double elapsedTime_ = 0.0;
    uint64_t totalFixedSteps_ = 0;
};

}  // namespace engine
