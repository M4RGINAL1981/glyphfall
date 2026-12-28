// TimeStep.cpp —fixed-timestep accumulator implementation.
#include "core/time/TimeStep.hpp"

#include <algorithm>

namespace glyphfall::core {

TimeStep::TimeStep(int fixedHz, int maxSubSteps) noexcept
  : fixedDt_(1.0 / static_cast<double>(fixedHz > 0 ? fixedHz : 60)),
    fixedHz_(fixedHz > 0 ? fixedHz : 60),
    maxSubSteps_(maxSubSteps > 0 ? maxSubSteps : 5) {}

int TimeStep::Update(double frameDt) {
  // Clamp pathological deltas (breakpoint, alt-tab, first frame).
  if (!(frameDt > 0.0)) frameDt = 0.0;
  if (frameDt > 0.25) frameDt = 0.25;

  accumulator_ += frameDt;

  int steps = 0;
  while (accumulator_ >= fixedDt_ && steps < maxSubSteps_) {
    accumulator_ -= fixedDt_;
    simTime_ += fixedDt_;
    ++stepCount_;
    ++steps;
  }

  // Spiral-of-death guard: drop surplus time if we could not catch up.
  if (steps >= maxSubSteps_ && accumulator_ >= fixedDt_) {
    accumulator_ = 0.0;
  }

  alpha_ = accumulator_ / fixedDt_;
  return steps;
}

void TimeStep::Reset() noexcept {
  accumulator_ = 0.0;
  alpha_ = 0.0;
}

} // namespace glyphfall::core
