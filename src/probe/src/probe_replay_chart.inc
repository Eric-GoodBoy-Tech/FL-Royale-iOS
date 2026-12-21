// A single display-list child of replay_time_controls. The engine supplies
// the parent transform, colour, touch capture and cancellation.
namespace {
#include "probe_replay_seek.inc"

struct ReplayChart {
  using Clock = std::chrono::steady_clock;
  using Rect = filter_menu::Rect;
  using Draw = bool (*)(void *, const float *, const unsigned char *, unsigned, float);

  const ReviewFrame *frame = nullptr;
  void *hud = nullptr, *group = nullptr, *strip = nullptr;
  void *node = nullptr, *brush = nullptr;
  void *back = nullptr, *forward = nullptr;
  float back_x = 0, forward_x = 0, strip_scale = 1;
  Rect track{}, outer{}, *hit = nullptr;
  float strip_width = 0;
  TimelineAxis axis{};
  TimelineLight glow;
  int finger = -1;
  bool resume = false;
  float pointer = 0, press = 0, expansion = 0;
  float release_press = 0, release_expansion = 0;
  Clock::time_point phase_start{};
  std::array<std::uintptr_t, 44> methods{};

  static ReplayChart &chart(void *view) { return *field<ReplayChart *>(view, 0x80); }

  void release() {
    if (!node) return;
    finger = -1;  // teardown must never resume a retiring controller
    filter_menu::detach(node);
    filter_menu::detach(brush);
    filter_menu::dispose(brush);
    filter_menu::dispose(node);
  }

  TimelineAxis layout() const {
    const float screen = *reinterpret_cast<float *>(image + 0x15C04C0);
    const float origin = field<float>(group, 0x20);
    const float margin = std::min(origin + outer.left, screen - origin - outer.right)
                         - track.height() * .2f;
    return {(track.left + track.right) / 2, track.width(),
            track.width() + 2 * std::max(0.f, margin)};
  }

  void attach(void *owner) {
    hud = owner;
    group = field<void *>(hud, 0x2B0);
    strip = field<void *>(hud, 0x2E8);
    back = field<void *>(hud, 0x2D8);
    forward = field<void *>(hud, 0x2D0);
    void *time = field<void *>(hud, 0x2E0);
    if (!group || !strip || !back || !forward || !time) return;
    const auto l = filter_menu::bounds(field<void *>(back, 0x80), group);
    const auto r = filter_menu::bounds(field<void *>(forward, 0x80), group);
    const auto base = filter_menu::bounds(strip, group);
    track = {l.right, base.top, r.left, base.bottom};
    outer = {l.left, base.top, r.right, base.bottom};
    strip_width = base.width();
    if (track.width() <= 0 || track.height() <= 0 || strip_width <= 0) return;
    brush = filter_menu::art("black_rect");
    if (!brush) return;
    back_x = field<float>(back, 0x20);
    forward_x = field<float>(forward, 0x20);
    strip_scale = field<float>(strip, 0x10);
    axis = layout();

    // Same container and owned hit rectangle as the stock slider (105F0C).
    node = native<void *(*)(void *, int)>(0xE2E24C)(filter_menu::allocate(0x88), 1);
    field<ReplayChart *>(node, 0x80) = this;
    auto &table = field<std::uintptr_t *>(node, 0);
    std::copy_n(table, methods.size(), methods.begin());
    methods[0x10 / 8] = reinterpret_cast<std::uintptr_t>(&draw);
    methods[0x110 / 8] = reinterpret_cast<std::uintptr_t>(&down);
    methods[0x118 / 8] = reinterpret_cast<std::uintptr_t>(&move);
    methods[0x120 / 8] = reinterpret_cast<std::uintptr_t>(&up);
    methods[0x128 / 8] = reinterpret_cast<std::uintptr_t>(&cancel);
    table = methods.data();
    hit = static_cast<Rect *>(filter_menu::allocate(sizeof(Rect)));
    *hit = track;
    native<void (*)(void *, Rect *)>(0xE2F3BC)(node, hit);
    field<unsigned char>(node, 0x48) = 1;
    field<unsigned char>(brush, 8) = 0;
    filter_menu::add(node, brush);
    filter_menu::add(group, node);

    // The clip owns these children. Only retire the HUD's two optional
    // update bindings (129150, 1292FC). Frame zero keeps the rim and sheen.
    field<unsigned char>(time, 8) = 0;
    native<void (*)(void *, int)>(0xE1D328)(strip, 0);
    field<void *>(hud, 0x2E0) = nullptr;
    field<void *>(hud, 0x2E8) = nullptr;
  }

  struct RGB { int r, g, b; };

  static RGB trend_color(float blue) {
    // The larger team area sets the hue. Boost small leads around 50%.
    const RGB edge = blue > 50 ? RGB{98, 197, 255} : RGB{255, 119, 119};
    const float d = std::min(std::abs(blue - 50.f) / 50.f, 1.f);
    const float t = 4 * d / (1 + 3 * d);
    auto mix = [t](int a, int b) { return int(a + (b - a) * t + .5f); };
    // At parity blend the team tint and original warm white equally.
    return {mix(232, edge.r), mix(223, edge.g), mix(223, edge.b)};
  }

  // Reuse one 32x32 native quad for every stroke, including the playhead.
  static bool draw(void *view, const float *matrix, const unsigned char *color,
                   unsigned flags, float dt) {
    auto &c = chart(view);
    if (!native<Draw>(0xE2EC50)(view, matrix, color, flags, dt)) return false;
    const auto paint = reinterpret_cast<Draw>(field<std::uintptr_t *>(c.brush, 0)[2]);
    auto quad = [&](float x, float y, float dx, float dy, float nx, float ny,
                    RGB tint, int alpha) {
      float *m = &field<float>(c.brush, 0x10);
      m[0] = dx / 32; m[1] = dy / 32;
      m[2] = nx / 32; m[3] = ny / 32;
      m[4] = x; m[5] = y;
      field<unsigned char>(c.brush, 0xC) = alpha;
      field<unsigned char>(c.brush, 0xD) = tint.r;
      field<unsigned char>(c.brush, 0xE) = tint.g;
      field<unsigned char>(c.brush, 0xF) = tint.b;
      paint(c.brush, matrix, color, flags, dt);
    };
    auto rect = [&](float left, float right, float y, float height, RGB tint, int alpha) {
      if (right > left)
        quad((left + right) / 2, y, right - left, 0, 0, height, tint, alpha);
    };
    const float center = (c.track.top + c.track.bottom) / 2;
    const float h = c.track.height();
    const float left = c.hit->left, right = c.hit->right;
    const float focus = c.finger >= 0 ? c.axis.time(c.pointer)
        : std::clamp(float(c.frame->tick) / c.frame->end_tick, 0.f, 1.f);
    const TimelineAxis::Lens lens(focus);
    auto x = [&](float tick) {
      return c.axis.project(tick / c.frame->end_tick, lens, c.press, c.expansion);
    };
    const float head = std::clamp(c.finger >= 0 ? c.pointer : x(c.frame->tick), left, right);
    const float inner = h - 6;  // keep the original rim clear
    rect(left, right, center, inner, {10, 23, 42}, int(24 + 24 * c.expansion));

    const auto &points = c.frame->points;
    constexpr float width = 3.2f;
    const float span = inner - width;
    struct Sample { float x, blue; };
    auto y = [&](Sample p) { return center + (.5f - p.blue * .01f) * span; };

    // The pressed curve extends behind the buttons. Clip both passes at
    // the same intersections instead of piling samples up on the edges.
    auto segments = [&](auto render) {
      if (points.empty()) return;
      float start = x(points.front().tick);
      for (std::size_t i = 1; i < points.size() && start < right; ++i) {
        const auto a = points[i - 1];
        while (i + 1 < points.size() && a.blue == points[i].blue &&
               points[i + 1].blue == a.blue) ++i;
        const auto b = points[i];
        const float end = x(b.tick);
        if (end > left && end > start) {
          auto sample = [&](float at) {
            return Sample{at, a.blue + (b.blue - a.blue) * ((at - start) / (end - start))};
          };
          render(sample(std::max(left, start)), sample(std::min(right, end)));
        }
        start = end;
      }
    };

    // Fill both sides of the same polyline before drawing it. Keep the stair
    // error below half a stroke, including steep segments on the compact axis.
    const float top = center - span / 2, bottom = center + span / 2;
    segments([&](Sample a, Sample b) {
      const float start = a.x, end = b.x;
      const float dy = y(b) - y(a);
      const int slices = 1 + int(std::abs(dy) / width);
      for (int k = 0; k < slices; ++k) {
        const float l = start + (end - start) * k / slices;
        const float r = start + (end - start) * (k + 1) / slices;
        const float split = y(a) + dy * (k + .5f) / slices;
        if (split > top)
          rect(l, r, (top + split) / 2, split - top, {221, 55, 72}, 105);
        if (split < bottom)
          rect(l, r, (split + bottom) / 2, bottom - split, {17, 150, 255}, 120);
      }
    });
    // The played tint and its trailing highlight share the exact scrub position.
    rect(left, head, center, inner, {80, 218, 255}, 8);
    rect(head, right, center, inner, {9, 20, 37}, 45);
    for (int i = 1; i <= 12; ++i) {
      const float reach = inner * .55f * i / 12;
      rect(std::max(left, head - reach), head, center, inner, {55, 231, 255}, 14 - i);
    }
    rect(left, right, center, 1, {255, 255, 255}, 64);
    if (c.expansion > 0) {
      const float unit = h / 74.f;
      for (int tick = 20; tick < c.frame->end_tick; tick += 20) {
        const float at = x(tick);
        if (at <= left || at >= right) continue;
        const bool major = tick % 200 == 0, medium = tick % 100 == 0;
        const float spacing = at - x(tick - 20);
        if (!major && spacing < (medium ? 1.5f : 4.5f) * unit) continue;
        rect(at - unit / 2, at + unit / 2, center, (major ? 14 : medium ? 8 : 5) * unit,
             {255, 255, 255}, int((major ? 237 : 136) * c.expansion));
      }
    }

    segments([&](Sample a, Sample b) {
      const float start = a.x, end = b.x;
      const float dx = end - start, dy = y(b) - y(a);
      const float length = std::hypot(dx, dy);
      if (length < .001f) return;
      const float across = width / length;
      const float along = 1 + .45f * across;
      // Subdivide sudden swings so that even a single jump passes through the neutral hue.
      const int count = 1 + std::abs(b.blue - a.blue) / 5;
      for (int k = 0; k < count; ++k) {
        const float t = (k + .5f) / count;
        const auto tint = trend_color(a.blue + (b.blue - a.blue) * t);
        quad(start + dx * t, y(a) + dy * t, dx * along / count, dy * along / count,
             -dy * across, dx * across, tint, 255);
      }
    });
    c.glow.render(*c.frame, c.axis, lens, c.press, c.expansion, left, right, span, width);
    for (const auto &run : c.glow.runs) {
      const float a = run.strength, hot = a*a*a;
      rect(run.left, run.right, center + run.y, run.height,
           {255, int(219 + 31*hot), int(96*hot)}, int(255*a + .5f));
    }
    auto playhead = [&](float radius, int alpha) {
      rect(std::max(left, head - radius), std::min(right, head + radius),
           center, inner, {43, 245, 255}, alpha);
    };
    playhead(7, 24);
    playhead(4, 48);
    playhead(2.5f, 85);
    playhead(1.4f, 255);
    return true;
  }

  float local_x(void *event) const {
    float x, y;
    native<void (*)(void *, float, float, float *, float *)>(0xE1762C)(
        group, field<float>(event, 0x34), field<float>(event, 0x38), &x, &y);
    return x;
  }

  static bool down(void *view, void *event) {
    auto &c = chart(view);
    void *ctrl = native<void *(*)()>(0x40A534)();
    if (!ctrl || c.finger >= 0 || !has_review()) return false;
    native<bool (*)(void *, void *)>(0xE2EC20)(view, event);
    c.finger = field<int>(event, 0x50);
    c.phase_start = Clock::now();
    c.axis = c.layout();
    c.pointer = c.local_x(event);
    c.resume = field<float>(ctrl, 0x74) > 0;
    if (c.resume) native<void (*)(void *, bool)>(0x128088)(c.hud, true);
    return true;
  }

  static bool move(void *view, void *event) {
    auto &c = chart(view);
    if (c.finger != field<int>(event, 0x50)) return false;
    c.pointer = c.local_x(event);
    return true;
  }

  void seek(void *ctrl, int target, StripCheckpoint *checkpoint = nullptr) {
    void *presenter = field<void *>(ctrl, 0x50);
    const int last_index = native<int (*)(void *)>(0x40EAE8)(ctrl) - 1;
    if (last_index >= 0) {
      const int end = native<int (*)(void *, int)>(0x40EB14)(ctrl, last_index);
      const int destination = std::min(end, target);
      const auto table = field<std::uintptr_t *>(presenter, 0);
      reinterpret_cast<void (*)(void *, float)>(table[0x9E0 / 8])(
          presenter, float(destination / 20 - frame->tick / 20));
      StripCheckpoint::seek(ctrl, destination, checkpoint);
      native<void (*)(void *)>(0x12893C)(hud);
    }
  }

  void finish(bool commit) {
    finger = -1;
    phase_start = Clock::now();
    release_press = press;
    release_expansion = expansion;
    void *ctrl = native<void *(*)()>(0x40A534)();
    if (!ctrl || !has_review() || field<void *>(ctrl, 0x50) == nullptr) return;
    if (commit) {
      const int target = std::lround(axis.time(pointer) * frame->end_tick / 20) * 20;
      seek(ctrl, target);
    }
    if (resume) native<void (*)(void *, bool)>(0x128088)(hud, false);
    native<void (*)(void *, bool)>(0x1280FC)(hud, true);
  }

  static bool up(void *view, void *event) {
    if (!move(view, event)) return false;
    native<bool (*)(void *, void *)>(0xE2EC00)(view, event);
    chart(view).finish(true);
    return true;
  }

  static void cancel(void *view, int id) {
    native<void (*)(void *, int)>(0xE2EB84)(view, id);
    if (chart(view).finger == id) chart(view).finish(false);
  }

  void update(void *owner) {
    if (!hud && frame->end_tick > 0) attach(owner);
    if (!node) return;
    if (finger < 0 && press == 0 && expansion == 0) return;
    const float elapsed = std::chrono::duration<float>(Clock::now() - phase_start).count();
    auto ease = [](float t) {
      const float remaining = 1 - std::clamp(t, 0.f, 1.f);
      return 1 - remaining * remaining * remaining;
    };
    const float previous = expansion;
    if (finger >= 0) {
      native<void (*)(void *, bool)>(0x1280FC)(hud, true);
      press = ease(elapsed / .125f);
      expansion = ease((elapsed - .5f) / .23f);
      // A drag past either compact edge can open the strip immediately.
      if (axis.full > axis.compact) {
        const float needed = (2 * std::abs(pointer - axis.center) - axis.compact)
                             / (axis.full - axis.compact);
        expansion = std::max(expansion, std::min(needed, 1.f));
      }
    } else {
      const float remaining = 1 - ease(elapsed / .19f);
      press = release_press * remaining;
      expansion = release_expansion * remaining;
    }
    if (previous == expansion) return;
    const float extra = (axis.full - axis.compact) * expansion / 2;
    hit->left = track.left - extra;
    hit->right = track.right + extra;
    filter_menu::move(back, back_x - extra, field<float>(back, 0x24));
    filter_menu::move(forward, forward_x + extra, field<float>(forward, 0x24));
    native<void (*)(void *, float)>(0xE17420)(strip, strip_scale * (1 + 2 * extra / strip_width));
  }
};
}  // namespace
