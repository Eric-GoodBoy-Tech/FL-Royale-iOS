#pragma once
#include "probe_replay_timeline.h"

namespace crprobe::replay {

// Indices identify the comparison's starting observation, never its receipt.
struct ReviewNavigation {
  std::vector<int> entries;
  int focus = -1, end = 0;
  std::size_t count = 0;

  // Ease between consecutive comparisons, lingering near either center.
  float position(const ReviewFrame &frame, int tick) const {
    int left = 0;
    for (int j = 1; j < int(entries.size()); ++j) {
      const int right = frame.points[entries[j]].tick;
      if (tick < right) {
        const int start = frame.points[entries[left]].tick;
        const float u = std::clamp(float(tick-start)/(right-start), 0.f, 1.f);
        return left + u*u*(3-2*u);
      }
      left = j;
    }
    return float(left);
  }

  void project(const ReviewFrame &frame, int tick) {
    const auto &points = frame.points;
    tick -= tick % 5;
    if (tick == focus && end == frame.end_tick && count == points.size()) return;
    focus = tick;
    count = points.size();
    end = frame.end_tick;
    entries.clear();
    if (end <= 0 || count < 2) return;
    const TimelineAxis::Lens lens(double(tick)/end);
    auto x = [&](int i) { return lens(double(points[i].tick)/end); };

    // Horizontal marginal of TimelineLight's radial kernel, before exposure.
    // Integrate each positive sample's two linear half-segments in battle
    // time. The common normalizing factor does not affect valley locations.
    constexpr int bins = 1024;
    constexpr double radius = .035 * bins;
    std::array<double, bins> density{};
    for (int i = 0; i+1 < int(count); ++i) {
      const auto weight = points[i+1].prior_delta;
      if (!(weight > 0)) continue;
      const double at = x(i);
      for (int j : {i-1, i+1}) {
        if (j < 0 || j+1 >= int(count)) continue;
        const double dx = x(j)-at;
        const double duration = std::abs(points[i].tick-points[j].tick);
        for (double u : {.25, .75}) {
          const double center = (at+dx*u)*bins-.5;
          const double mass = weight*duration*(1-u);
          for (int b = 0; b < bins; ++b) {
            const double r = b-center;
            density[b] += mass/(radius*radius+r*r);
          }
        }
      }
    }
    // One entry per basin. Pick the first positive source frame, even on
    // a long rising edge. Empty basins have no actionable comparison.
    int b = 1;
    bool occupied = false;
    for (int i = 0; i+1 < int(count); ++i) {
      if (!(points[i+1].prior_delta > 0)) continue;
      const double at = x(i)*bins;
      for (; b+1 < bins && b+.5 <= at; ++b)
        if (density[b-1] > density[b] && density[b] <= density[b+1]) occupied = false;
      if (!occupied) entries.push_back(i);
      occupied = true;
    }
  }
};
}  // namespace crprobe::replay
