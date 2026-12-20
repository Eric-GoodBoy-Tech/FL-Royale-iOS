#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>

namespace crprobe::replay {

struct ReviewMove {
  float strength = 0;
  int card = 0;
  int slot = -1;
  int x = 0, y = 0;
  int form = 0, cost = 0, cell = -1;
  // For a skill, card/form identify the native action and controller slot.
  // x/y carry the exact native object key across the takeover boundary.
  bool skill() const { return slot == -1 && card > 0; }
};

struct ReviewPortrait {
  int identity = 0;  // card, zero for wait, negative character ID for a skill
  std::uint32_t parameter = 0;
};

struct ReviewPoint {
  int tick;
  int blue;
  // U carries the comparison for T, the preceding observation.
  float prior_delta = 0;
  std::array<std::array<ReviewMove, 3>, 2> moves{};
  std::array<ReviewPortrait, 2> prior_pair{};
};

// A HUD owns its copy of the append-only series for one playback.
struct ReviewFrame {
  int tick = 0;
  int end_tick = 0;
  std::optional<ReviewPoint> live;
  std::vector<ReviewPoint> points;
};

// Fractions are relative to the full replay. The 180 s design reference
// fixes the lens shape for short games and overtime alike.
struct TimelineAxis {
  static constexpr double sigma = 15.44 / 180.;
  static constexpr double magnification = 3.;

  static double cdf(double x) {
    return .5 * std::erfc(-x / (sigma * std::sqrt(2.)));
  }

  struct Lens {
    double center, low, span;

    explicit Lens(double focus)
        : center(focus + .12 * sigma * (1 - 2 * focus)),
          low(cdf(-center)), span(cdf(1 - center) - low) {}

    double operator()(double t) const {
      static const double peak = 1 / (sigma * std::sqrt(2 * std::acos(-1.)) *
                                      (cdf(.5) - cdf(-.5)));
      static const double weight = (magnification - 1) / (peak - 1);
      return t + weight * ((cdf(t - center) - low) / span - t);
    }
  };

  float center, compact, full;

  // Invert the same stationary mapping at every phase of the gesture.
  // Each candidate time acts as its own focus, independent of touch-down.
  double anchor(double t) const { return center + full * (Lens(t)(t) - .5); }

  float time(float x) const {
    if (x <= center - full / 2) return 0;
    if (x >= center + full / 2) return 1;
    double lo = 0, hi = 1;
    for (int i = 0; i < 24; ++i) {
      const double mid = (lo + hi) / 2;
      if (anchor(mid) < x) lo = mid;
      else hi = mid;
    }
    return (lo + hi) / 2;
  }

  float project(float t, const Lens &lens, float press, float expansion) const {
    double x = center + compact * (t - .5);
    if (press > 0 && expansion < 1) x += press * (anchor(t) - x);
    if (expansion > 0) x += expansion * (center + full * (lens(t) - .5) - x);
    return x;
  }
};

// Integrate in battle seconds before applying exposure. One normalized
// radial profile provides both the line core and its falloff. Runs share
// the chart's native brush, parent transform, clipping and lifetime.
struct TimelineLight {
  struct Run { float left, right, y, height, strength; };
  std::vector<Run> runs;
  std::vector<float> light;
  std::array<float, 12> key{};

  void render(const ReviewFrame &frame, TimelineAxis axis, const TimelineAxis::Lens &lens,
              float press, float expansion, float left, float right, float span, float stroke) {
    const auto &points = frame.points;
    const std::array<float, 12> state{float(points.size()), float(frame.end_tick),
        axis.center, axis.compact, axis.full, press, expansion,
        expansion > 0 ? float(lens.center) : 0.f, left, right, span, stroke};
    if (key == state) return;
    key = state;
    runs.clear();
    if (points.size() < 3 || right <= left || frame.end_tick <= 0) return;
    const float radius = .44f * stroke, pitch = radius;
    const int cols = int(std::ceil((right - left) / pitch));
    const int half = int(std::floor((span + stroke) / (2 * pitch)));
    const int rows = 2 * half;
    light.assign(cols * rows, 0.f);
    auto x = [&](const ReviewPoint &p) {
      return (axis.project(float(p.tick) / frame.end_tick, lens, press, expansion) - left) / pitch;
    };
    auto y = [&](const ReviewPoint &p) { return half + (.5f - p.blue * .01f) * span / pitch; };
    // D_i is delivered with sample i+1. The terminal point has no model value.
    for (std::size_t i = 1; i + 1 < points.size(); ++i) {
      const auto &a = points[i-1], &b = points[i];
      const float d0 = std::max(0.f, b.prior_delta);
      const float d1 = std::max(0.f, points[i+1].prior_delta);
      if (d0 + d1 == 0) continue;
      const float x0 = x(a), y0 = y(a), dx = x(b) - x0, dy = y(b) - y0;
      const int n = std::max(3, int(std::ceil(std::hypot(dx, dy) / .56f)));
      const float dt = (b.tick - a.tick) / (20.f * n);
      for (int k = 0; k < n; ++k) {
        const float u = (k + .5f) / n;
        deposit(cols, rows, x0 + dx*u, y0 + dy*u, dt * (d0 + (d1-d0)*u));
      }
    }
    // Scale exposure by cell area in the reference chart's stroke units.
    const float exposure = 4600.f * std::pow(stroke / (3.6f * pitch), 2.f);
    for (int j = 0; j < rows; ++j) {
      int start = 0, level = 0;
      for (int i = 0; i <= cols; ++i) {
        const float energy = i < cols ? light[j*cols+i] : 0.f;
        const int next = energy > 0 ? int(-32.f * std::expm1(-exposure * energy) + .5f) : 0;
        if (next == level) continue;
        if (level) runs.push_back({left + start*pitch, std::min(right, left + i*pitch),
                                  (j + .5f - half)*pitch, pitch, level/32.f});
        level = next;
        start = i;
      }
    }
  }

  void deposit(int cols, int rows, float x, float y, float mass) {
    constexpr int reach = 14;
    const int l = int(std::floor(x)) - reach, t = int(std::floor(y)) - reach;
    constexpr int size = 2 * reach + 1;
    float weights[size][size], total = 0;
    // Normalize before clipping so light behind a button stays behind it.
    for (int j = 0; j < size; ++j) {
      const float dy = t + j + .5f - y;
      for (int i = 0; i < size; ++i) {
        const float dx = l + i + .5f - x;
        const float q = 1 + dx*dx + dy*dy;
        weights[j][i] = 1 / (q * std::sqrt(q));
        total += weights[j][i];
      }
    }
    const float gain = mass / total;
    for (int j = std::max(0, -t); j < std::min(size, rows-t); ++j)
      for (int i = std::max(0, -l); i < std::min(size, cols-l); ++i)
        light[(t+j)*cols+l+i] += gain * weights[j][i];
  }
};

// Results are emitted in simulation order. Seeking selects the last sample
// at or before the active simulation tick.
inline const ReviewPoint *review_at(const std::vector<ReviewPoint> &points, int tick) {
  if (points.empty() || tick > points.back().tick) return nullptr;
  const auto after = std::upper_bound(points.begin(), points.end(), tick,
      [](int tick, const ReviewPoint &point) { return tick < point.tick; });
  if (after == points.begin()) return nullptr;
  return &*(after - 1);
}

}  // namespace crprobe::replay
