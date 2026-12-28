// TimeStep.hpp —fixed-timestep accumulator for deterministic simulation.
#pragma once

#include <cstdint>

namespace glyphfall::core {

class TimeStep {
public:
  // fixedHz: simulation rate (e.g. 60). maxSubSteps caps catch-up work
  // to protect against the spiral of death; surplus time is discarded.
  TimeStep(int fixedHz = 60, int maxSubSteps = 5) noexcept;

  // Feed a real frame delta in seconds. Returns number of fixed steps run.
  // After Update, Alpha() gives the interpolation factor for rendering.
  int Update(double frameDt);

  // Reset accumulator (e.g. after pause/unfocus).
  void Reset() noexcept;

  double FixedDt() const noexcept { return fixedDt_; }
  double Alpha() const noexcept { return alpha_; }
  double SimTime() const noexcept { return simTime_; }
  uint64_t StepCount() const noexcept { return stepCount_; }
  int FixedHz() const noexcept { return fixedHz_; }

private:
  double fixedDt_;
  int fixedHz_;
  int maxSubSteps_;
  double accumulator_{0.0};
  double alpha_{0.0};
  double simTime_{0.0};
  uint64_t stepCount_{0};
};

} // namespace glyphfall::core
