// Native replay HUD callbacks share the image bindings installed by probe_battle_log.cpp.
namespace {

#include "probe_replay_strategy.inc"
#include "probe_replay_strip.inc"

struct ReviewPane {
  void *pane = nullptr;
  void *clip = nullptr;
  void *label = nullptr;
  void *icon = nullptr;
  void *extension = nullptr;
  void *background = nullptr;
  float edge = 0;
  float travel = 0;

  void slide(float progress) const {
    filter_menu::move(extension, 0, edge + travel * progress);
    field<unsigned char>(extension, 0x08) = progress > 0;
  }
};

struct ReviewControls {
  void *pause = nullptr;
  float rest = 0, gap = 0;
  filter_menu::Rect play_bounds{};

  void attach(void *hud) {
    // 1262F8/126354 create the two native buttons in replay_HUD_left.
    // Move the hit owners with their art. Their identities and listeners stay put.
    void *play = field<void *>(hud, 0x2C0);
    void *speed = field<void *>(hud, 0x2C8);
    if (!play || !speed) {
      os_log_error(OS_LOG_DEFAULT, "Replay controls missing play=%d speed=%d", !!play, !!speed);
      return;
    }
    // The clip can carry the placement inside a zero-origin hit owner.
    auto *parent = field<void *>(hud, 0x2A8);
    play_bounds = filter_menu::bounds(play, parent);
    const auto speed_bounds = filter_menu::bounds(speed, parent);
    const float distance = (speed_bounds.top + speed_bounds.bottom -
                            play_bounds.top - play_bounds.bottom) * .5f;
    if (distance == 0 || play_bounds.width() <= 0 || play_bounds.height() <= 0) {
      os_log_error(OS_LOG_DEFAULT, "Replay controls invalid bounds w=%f h=%f dy=%f",
                   play_bounds.width(), play_bounds.height(), distance);
      return;
    }
    pause = play;
    rest = field<float>(play, 0x24) + distance;
    gap = distance * .5f;
    filter_menu::move(speed, field<float>(speed, 0x20), field<float>(speed, 0x24) - distance);
    slide(0);
  }

  void slide(float progress, void *action = nullptr) const {
    if (!pause) return;
    filter_menu::move(pause, field<float>(pause, 0x20), rest + gap * progress);
    if (action) filter_menu::move(action, (play_bounds.left + play_bounds.right) * .5f,
        play_bounds.bottom * .5f + play_bounds.top * .5f + gap * (4 + progress));
  }
};

struct ReplayReviewHud {
  void *hud = nullptr;
  ReviewPane sides[2]{};
  ReviewFrame frame;
  ReplayChart chart;
  StrategyTile tiles[3]{};
  ReplayStrip strip;
  ReviewControls controls;
  DeploymentPreview preview;
  BranchButton action;
  int choice = -1, locked = -1;
  bool tracking = false;
  std::optional<ReviewMove> selected;
  bool was_branch = false;

  void reset_choice() {
    choice = locked = -1;
    selected.reset();
    tracking = false;
    preview.clear();
  }
  void *trigger = nullptr;
  bool expanded = false;
  int blue = -2;
  float top = 0;
  float bottom = 0;
  float normal_scale = 0;
  float open_scale = 0;
  float clock_y[2]{};

  // 126148 and 1261D8 store the normal and overtime roots on the HUD.
  void *clock_root(int i) const { return field<void *>(hud, 0x150 + i * sizeof(void *)); }

  void release() {
    request_candidates(false);
    preview.clear();
    preview.hit.release();
    action.release();
    chart.release();
    strip.release();
    for (auto &tile : tiles) tile.release();
    if (trigger) {
      filter_menu::detach(trigger);
      filter_menu::dispose(trigger);
    }
    for (auto &side : sides) {
      if (!side.extension) continue;
      filter_menu::detach(side.extension);
      filter_menu::detach(side.background);
      filter_menu::dispose(side.background);
      filter_menu::dispose(side.extension);
    }
    *this = {};
  }
};

ReplayReviewHud review_hud;

bool ReplayStrip::down(void *view, void *event) {
  auto &r = review_hud;
  auto &s = r.strip;
  if (!r.hud || !has_review() || !r.expanded || r.chart.finger >= 0 ||
      in_branch() || s.finger >= 0 || !s.size()) return false;
  native<bool (*)(void *, void *)>(0xE2EC20)(view, event);
  s.finger = field<int>(event, 0x50);
  const float x = s.local(event);
  s.origin = x+s.cursor;
  s.direction = x < -1.5f ? -1 : x > 1.5f ? 1 : 0;
  s.pressed = s.direction ? s.adjacent(r.frame, s.direction) : -1;
  if (!s.direction)
    for (const auto &g : s.pool)
      if (g.used && std::abs(g.position-x) < .5f) s.pressed = g.tick;
  s.dragging = false;
  s.velocity = 0;
  s.motion = Clock::now();
  s.resume = {};
  return true;
}

bool ReplayStrip::move(void *, void *event) {
  auto &s = review_hud.strip;
  if (s.finger != field<int>(event, 0x50)) return false;
  const float p = s.origin-s.local(event);
  if (s.dragging || std::abs(p-s.cursor) > .07f) {
    s.dragging = true;
    const auto now = Clock::now();
    const float dt = std::chrono::duration<float>(now-s.motion).count();
    const float next = s.limit(p);
    if (dt > 0) s.velocity += ((next-s.cursor)/dt-s.velocity)*(1-std::exp(-25.f*dt));
    s.motion = now;
    s.cursor = next;
  }
  return true;
}

bool ReplayStrip::up(void *view, void *event) {
  auto &r = review_hud;
  auto &s = r.strip;
  if (!move(view, event)) return false;
  native<bool (*)(void *, void *)>(0xE2EC00)(view, event);
  s.finger = -1;
  if (!r.expanded || in_branch() || !has_review() || r.chart.finger >= 0) return true;
  if (s.dragging) {
    s.dragging = false;
    const float coast = std::clamp(s.velocity*.09f, -1.f, 1.f);
    s.destination = s.limit(std::round(s.cursor+coast));
    s.resume = Clock::now()+std::chrono::milliseconds(850);
    return true;
  }
  auto *ctrl = native<void *(*)()>(0x40A534)();
  if (s.pressed < 0 || !ctrl || !field<void *>(ctrl, 0x50)) return true;
  const int target = s.pressed;
  StripCheckpoint checkpoint;
  if (!checkpoint.prepare(ctrl, target)) return true;
  r.reset_choice();
  native<void (*)(void *, bool)>(0x128088)(r.hud, true);
  r.chart.seek(ctrl, target, &checkpoint);
  native<void (*)(void *, bool)>(0x1280FC)(r.hud, true);
  s.select_group(s.pressed);
  return true;
}

void ReplayStrip::cancel(void *view, int id) {
  native<void (*)(void *, int)>(0xE2EB84)(view, id);
  auto &s = review_hud.strip;
  if (s.finger == id) {
    s.finger = -1;
    s.dragging = false;
  }
}

bool ReplayStrip::draw(void *view, const float *matrix, const unsigned char *color,
                       unsigned flags, float dt) {
  using Draw = ReplayChart::Draw;
  // The decoration owns only a hidden brush. Native traversal reports
  // visible children, so its result cannot gate our manual strokes.
  const bool drewChildren = native<Draw>(0xE2EC50)(view, matrix, color, flags, dt);
  auto &s = review_hud.strip;
  if (!s.brush) return drewChildren;
  const auto paint = reinterpret_cast<Draw>(field<std::uintptr_t *>(s.brush, 0)[2]);
  auto chevron = [&](float x, float length, float weight, int dir, int alpha) {
    auto *brush = s.brush;
    float *m = &field<float>(brush, 0x10);
    for (int pass : {0, 1}) {
      const float w = weight*(pass ? 1 : 1.65f);
      field<unsigned char>(brush, 0xC) = pass ? alpha : alpha*3/4;
      for (int k = 0; k < 3; ++k) field<unsigned char>(brush, 0xD+k) = pass ? 255 : 27;
      for (int sign : {-1,1}) {
        m[0] = length*.75f/32; m[1] = length*sign*dir/32;
        m[2] = -w*sign*dir/32; m[3] = w*.75f/32;
        m[4] = x; m[5] = s.content_center()-sign*(length-weight*.45f)/2;
        paint(brush, matrix, color, flags, dt);
      }
    }
  };
  // One chamfered panel per comparison. The selection belongs to the
  // whole comparison, including wait and ability portraits.
  auto panel = [&](float x, float half, float h, int alpha, int red, int green, int blue) {
    float *m = &field<float>(s.brush, 0x10);
    field<unsigned char>(s.brush, 0xC) = alpha;
    field<unsigned char>(s.brush, 0xD) = red;
    field<unsigned char>(s.brush, 0xE) = green;
    field<unsigned char>(s.brush, 0xF) = blue;
    m[1] = m[2] = 0;
    m[4] = x;
    const float r = std::min(h*.16f, s.pitch*.042f);
    auto band = [&](float width, float y, float height) {
      m[0] = width/32; m[3] = height/32; m[5] = s.panel_center()+y;
      paint(s.brush, matrix, color, flags, dt);
    };
    band(2*half, 0, 2*(h-r));
    for (int i=0; i<4; ++i) {
      const float y = (i+.5f)*r/4;
      const float w = 2*(half-r+std::sqrt(r*r-y*y));
      band(w, -(h-r+y), r/4);
      band(w, h-r+y, r/4);
    }
  };
  for (const auto &g : s.pool) if (g.used && std::abs(g.position) < 1.5f) {
    const int a = field<unsigned char>(g.pair[0].node, 0xC);
    if (!a) continue;
    const bool active = g.tick == s.selected;
    const float x = g.position*s.pitch, half = s.pitch*.469f, h = s.height*.35f;
    const float edge = std::min(s.pitch, 1.5f*s.height)*(active ? .014f : .009f);
    if (active) {
      for (int i = 3; i > 0; --i) {
        const float spread = i*edge*.65f;
        panel(x, half+spread, h+spread, a/(2*i+1), 255, 174, 18);
      }
      panel(x, half, h, a, 255, 239, 145);
    } else {
      panel(x, half, h, a/2, 255, 164, 124);
    }
    panel(x, half-edge, h-edge, a*9/10, 65, 27, 29);
    chevron(x, .064f*s.pitch, .024f*s.pitch, 1, a);
  }
  for (int dir : {-1,1})
    chevron(dir*1.65f*s.pitch, s.pitch*.105f, s.pitch*.045f, dir,
            in_branch() || s.adjacent(review_hud.frame,dir) < 0 ? 70 : 255);
  return true;
}

void toggle_review(void *, void *button) {
  auto &r = review_hud;
  if (!r.hud || !has_review() || r.chart.finger >= 0) return;
  if (button == r.trigger && !in_branch()) {
    r.expanded = !r.expanded;
    r.strip.follow();
  } else if (button == r.action.node) {
    if (r.strip.pending || r.strip.finger >= 0) return;
    r.preview.clear();
    if (in_branch()) exit_branch(true);
    else if (r.expanded) {
      start_branch(r.hud, r.selected ? &*r.selected : nullptr);
    }
  }
}

using ReviewClick = void (*)(void *, void *);
constexpr ReviewClick review_listener_table[] = {nullptr, &toggle_review};
const ReviewClick *review_listener = review_listener_table;

bool ReviewHit::down(void *node, void *event) {
  auto &r = review_hud;
  auto &tile = get(node);
  if (!r.hud || !has_review() || r.chart.finger >= 0 || in_branch() ||
      !r.expanded || !r.frame.live || r.strip.pending || r.strip.finger >= 0) return false;
  native<bool (*)(void *, void *)>(0xE2EC20)(node, event);
  native<void (*)(void *, bool)>(0x128088)(r.hud, true);
  if (tile.index >= 0) r.choice = !r.tracking && r.choice == tile.index ? -1 : tile.index;
  r.tracking = false;
  r.locked = r.frame.tick;
  if (r.choice < 0) r.selected.reset();
  else r.selected = r.frame.live->moves[0][r.choice];
  native<void (*)(void *, bool)>(0x1280FC)(r.hud, true);
  return true;
}

void attach_strategy(ReplayReviewHud &r) {
  StrategyLayout layout;
  const float screen = *reinterpret_cast<float *>(image + 0x15C04C0);
  for (int i = 0; i < 2; ++i) {
    auto &side = r.sides[i];
    auto rect = filter_menu::bounds(side.background, side.extension);
    // Background artwork bleeds beyond the viewport. Use the same visible
    // interval for the slot centers and the three hit targets.
    float left, right, y;
    const auto local = native<void (*)(void *, float, float, float *, float *)>(0xE1762C);
    local(side.extension, 0, 0, &left, &y);
    local(side.extension, screen, 0, &right, &y);
    if (right > left) {
      const float inset = (right - left) * .025f;
      rect.left = std::max(rect.left, left + inset);
      rect.right = std::min(rect.right, right - inset);
    }
    const float w = rect.width()/3, h = std::abs(side.travel);
    if (i == 1) {
      r.strip.attach(side.extension, rect.width(), h, layout);
      filter_menu::move(r.strip.node, (rect.left+rect.right)*.5f, -side.travel/2);
    } else {
      for (int j = 0; j < 3; ++j) {
        auto &tile = r.tiles[j];
        tile.attach(side.extension, w, h, j, true, layout);
        filter_menu::move(tile.node, rect.left + w*(j+.5f), -side.travel/2);
      }
    }
    field<unsigned char>(side.extension, 0x48) = 1;
  }
  auto *pause = r.controls.pause;
  if (!pause) return;
  auto *parent = field<void *>(pause, 0x38);
  const auto &rect = r.controls.play_bounds;
  r.action.attach(parent, rect, &review_listener);
  r.preview.hit.attach(r.sides[0].clip, rect.width(), rect.height(), -1, true);
}

struct StrategyCaption {
  std::string_view locale;
  const char *start, *exit, *skill, *wait;
};

const StrategyCaption &strategy_caption() {
  static constexpr StrategyCaption captions[] = {
    {"EN","AI","Exit","Skill","Wait"}, {"FR","IA","Sortir","Pouvoir","Attente"},
    {"DE","KI","Ende","Fähigkeit","Warten"}, {"ES","IA","Salir","Habilidad","Esperar"},
    {"IT","IA","Esci","Abilità","Attendi"}, {"NL","AI","Stop","Vaardigheid","Wacht"},
    {"NO","KI","Avslutt","Evne","Vent"}, {"TR","YZ","Çık","Yetenek","Bekle"},
    {"JP","AI","終了","スキル","待機"}, {"KR","AI","종료","스킬","대기"},
    {"RU","ИИ","Выход","Навык","Ждать"}, {"AR","AI","خروج","مهارة","انتظار"},
    {"PT","IA","Sair","Habilidade","Esperar"}, {"CN","推演","退出","技能","等待"},
    {"CNT","推演","退出","技能","等待"}, {"FA","AI","خروج","مهارت","انتظار"},
    {"ID","AI","Keluar","Skill","Tunggu"}, {"MS","AI","Keluar","Kemahiran","Tunggu"},
    {"TH","AI","ออก","ทักษะ","รอ"}, {"FI","AI","Poistu","Kyky","Odota"},
    {"VI","AI","Thoát","Kỹ năng","Chờ"},
  };
  const auto locale = battle_log::filter_captions(filter_menu::current_locale()).locale;
  for (const auto &entry : captions) if (entry.locale == locale) return entry;
  return captions[0];
}

void update_strategy(ReplayReviewHud &r, const ReviewPoint *point, float seconds) {
  const auto &frame = r.frame;
  const bool branch = in_branch();
  if (r.was_branch != branch) {
    r.was_branch = branch;
    r.reset_choice();
    if (!branch && r.chart.group) field<unsigned char>(r.chart.group, 8) = 1;
    if (auto *quit = field<void *>(r.hud, 0x338)) field<unsigned char>(quit, 8) = !branch;
  }
  if (branch) {
    native<void (*)(void *, bool)>(0x1280FC)(r.hud, true);
    if (r.chart.group) field<unsigned char>(r.chart.group, 8) = 0;
  }
  const auto &text = strategy_caption();
  if (r.action.node) {
    field<unsigned char>(r.action.node, 8) = branch || (r.expanded && can_branch());
    r.action.title(branch ? text.exit : text.start);
  }
  if (!r.expanded) { r.reset_choice(); return; }
  auto *ctrl = native<void *(*)()>(0x40A534)();
  const bool playing = ctrl && field<float>(ctrl, 0x74) > 0;
  auto &strip = r.strip;
  if (!branch && strip.node) {
    if (r.chart.finger >= 0) strip.follow();
    strip.sync_selection(frame.tick, playing);
    auto *hand = native<void *(*)(void *, int)>(0x130F44)(r.sides[0].pane, 0);
    strip.update(frame, hand, text.wait, text.skill);
    if (strip.pending) {
      if (point && point->tick == frame.tick - frame.tick%5 && point->moves[0][0].strength > 0) {
        r.choice = 0;
        r.locked = frame.tick;
        r.selected = point->moves[0][0];
        strip.pending = false;
      } else point = nullptr;
    }
  }
  if (r.locked >= 0 && !playing && r.locked != frame.tick) r.reset_choice();
  if (playing && r.choice >= 0) { r.tracking = true; r.selected.reset(); r.choice = 0; r.locked = -1; }
  if (!playing && r.tracking && r.chart.finger < 0 && point) {
    r.tracking = false;
    r.locked = frame.tick;
    r.selected = point->moves[0][0];
  }
  const auto now = std::chrono::duration<double>(ReplayChart::Clock::now().time_since_epoch()).count();
  const int pulse = 175 + int(75*std::sin(now*6));
  for (int j = 0; j < 3; ++j) {
    auto &tile = r.tiles[j];
    const auto move = point ? point->moves[0][j] : ReviewMove{};
    const bool visible = move.strength > 0;
    field<unsigned char>(tile.node, 8) = visible;
    if (!visible) continue;
    // The first hand view supplies the owning player for non-hand skills.
    auto *hand = move.slot >= 0 || move.skill()
        ? native<void *(*)(void *, int)>(0x130F44)(r.sides[0].pane, std::max(0, move.slot)) : nullptr;
    tile.bind(hand, move, seconds);
    tile.select(r.tracking ? pulse : r.choice == j ? 255 : 0);
    const char *kind = move.slot >= 0 || tile.skill_visible ? "" : move.skill() ? text.skill : text.wait;
    tile.title(kind, int(std::round(move.strength*100)));
  }
  if (r.choice >= 0 && point && !branch) {
    const auto &move = point->moves[0][r.choice];
    auto *hand = move.slot >= 0 ? native<void *(*)(void *, int)>(0x130F44)(r.sides[0].pane, move.slot) : nullptr;
    r.preview.update(hand, &move, seconds);
  } else r.preview.clear();
}

// HUD and camera have different stage roots. Compare their edges in the
// pivot parent's space, independent of the camera's current zoom.
float camera_y(void *clip, float y, void *parent) {
  float x, screen_y, local_x, local_y;
  native<void (*)(void *, float, float, float *, float *, bool)>(0xE175C8)(
      clip, 0, y, &x, &screen_y, false);
  native<void (*)(void *, float, float, float *, float *)>(0xE1762C)(
      parent, x, screen_y, &local_x, &local_y);
  return local_y;
}

void measure_review_field(void *arena) {
  // CD798 is the arena-local projection used by entity markers. Its inputs
  // are half tiles. Project both ends, including the rows behind the kings.
  const auto project = native<void (*)(void *, float *, float *, int, float, float, float)>(0xCD798);
  const float height = native<int (*)(void *)>(0xCDF1C)(arena);
  float x, start, end;
  project(arena, &x, &start, 0, 0, 0, 0);
  project(arena, &x, &end, 0, 0, height, 0);
  // CC85C attaches health and level markers to layer 12. Measure once per
  // HUD after layout, before deployed units can change the layer bounds.
  void *markers = field<void *>(arena, 0x88 + 12 * sizeof(void *));
  if (!markers || height <= 0) return;
  const auto labels = filter_menu::bounds(markers, arena);
  review_hud.top = std::min(start, end);
  review_hud.bottom = std::max(start, end);
  if (labels.height() > 0) {
    review_hud.top = std::min(review_hud.top, labels.top);
    review_hud.bottom = std::max(review_hud.bottom, labels.bottom);
  }
}

bool owns_review_camera(void *presenter) {
  return review_hud.hud && field<void *>(presenter, 0x2F0) == review_hud.hud;
}

void step_review_camera(void *presenter, float battle_seconds, float frame_seconds) {
  const float dt = owns_review_camera(presenter) ? frame_seconds : battle_seconds;
  native<void (*)(void *, float)>(0x363578)(presenter, dt);
}

float review_camera_target(void *presenter) {
  const float normal = native<float (*)(void *)>(0x3677CC)(presenter);
  auto &review = review_hud;
  if (!owns_review_camera(presenter)) return normal;
  if (field<void *>(presenter, 0x300) || field<float>(presenter, 0x344) >= 1) {
    review.expanded = false;
  }
  if (!review.expanded || review.top == review.bottom) {
    if (review.normal_scale) review.normal_scale = normal;
    return normal;
  }

  void *arena = field<void *>(presenter, 0x2E0);
  void *pivot = field<void *>(presenter, 0x270);
  void *parent = field<void *>(pivot, 0x38);
  if (!parent) return normal;

  // 362FA8 lays out the arena under the pivot. Fit each half independently
  // about the native origin, leaving the base transform and rotation intact.
  const float origin = field<float>(pivot, 0x24);
  const float translation = field<float>(arena, 0x24);
  const float scale = field<float>(arena, 0x1C);
  const float base = field<float>(presenter, 0x280);
  const auto limit = [&](const ReviewPane &side, float boundary) {
    const float edge = camera_y(side.clip, side.edge + side.travel, parent);
    return (edge - origin) / ((translation + scale * boundary) * base);
  };
  const float fit = std::min(limit(review.sides[1], review.top),
                             limit(review.sides[0], review.bottom));
  review.normal_scale = normal;
  review.open_scale = fit > 0 ? std::min(normal, fit) : normal;
  return review.open_scale;
}

// Run after the native camera step, even when the displayed percentage stays
// the same. Reversing the target preserves the in-flight camera position.
void update_review_panels() {
  auto &review = review_hud;
  if (review.top != review.bottom && !review.normal_scale) return;
  void *presenter = native<void *(*)()>(0x368500)();
  if (!presenter || !owns_review_camera(presenter)) return;
  if (review.top == review.bottom) {
    void *arena = field<void *>(presenter, 0x2E0);
    if (arena) measure_review_field(arena);
  }
  if (!review.normal_scale) return;
  const float current = field<float>(presenter, 0x28C);
  const float span = review.normal_scale - review.open_scale;
  const float progress = span > 0
      ? std::clamp((review.normal_scale - current) / span, 0.f, 1.f)
      : float(review.expanded);
  for (const auto &side : review.sides) side.slide(progress);
  // Both HUD_topRight_replay clips own timeLeft and elixirRegen. The
  // overtime clip can be detached until the native handoff at 12A6BC.
  const auto &upper = review.sides[1];
  const float offset = camera_y(upper.clip, upper.edge + upper.travel * progress, review.hud)
                     - camera_y(upper.clip, upper.edge, review.hud);
  for (int i = 0; i < 2; ++i) {
    if (void *clock = review.clock_root(i))
      filter_menu::move(clock, field<float>(clock, 0x20), review.clock_y[i] + offset);
  }
  review.controls.slide(progress, review.action.node);
  if (!review.expanded && progress == 0) review.normal_scale = 0;
}

bool assemble_review_pane(ReplayReviewHud &review, int index) {
  const bool upper = index == 1;
  auto &side = review.sides[index];
  side.pane = field<void *>(review.hud, 0x90 + 8 * index);
  if (!side.pane || field<void *>(side.pane, 0x108) != review.hud ||
      field<int>(side.pane, 0x200) != index) return false;
  side.clip = field<void *>(side.pane, 0x90);
  if (!side.clip) return false;
  const auto child = native<void *(*)(void *, const char *)>(0xE1DF94);
  side.label = filter_menu::text_field(side.clip, "clan");
  void *panel = child(side.clip, "panel");
  side.icon = child(side.clip, "clan_icon");
  if (!side.label || !panel || !side.icon) return false;
  const auto hand = filter_menu::bounds(panel, side.clip);

  void *layout = filter_menu::art(upper ? "Replay_HUD_2v2_ladder_enermy_topMiddle"
                                       : "Replay_HUD_2v2_ladder_player_bottomMiddle");
  if (!layout) return false;
  void *info = child(layout, "info");
  void *back = child(layout, "panel_back");
  void *button_art = child(layout, "info_button");
  void *placeholder = info ? child(info, "panel") : nullptr;
  if (!placeholder || !back || !button_art) {
    filter_menu::dispose(layout);
    return false;
  }
  const auto base = filter_menu::bounds(back, layout);
  const auto strip = filter_menu::bounds(placeholder, layout);
  side.edge = upper ? hand.bottom : hand.top;
  side.travel = upper ? strip.bottom - base.bottom : strip.top - base.top;
  const float height = upper ? side.travel : -side.travel;
  if (height <= 0 || height > strip.height()) {
    filter_menu::dispose(layout);
    return false;
  }

  // Stock replay assembly (12F194) preserves the slot's team tint.
  const filter_menu::String slot("panel"), skin("panel_replay");
  side.background = native<void *(*)(void *, const filter_menu::String *, void *,
                                     const filter_menu::String *)>(0x0F4484)(
      info, &slot, filter_menu::ui_file(), &skin);
  if (!side.background) {
    filter_menu::dispose(layout);
    return false;
  }
  native<void (*)(void *, int)>(0xE1D328)(side.background, 0);
  const auto local = filter_menu::bounds(side.background, info);

  if (!upper) {
    void *button = native<void *(*)(void *)>(0x0F84F4)(filter_menu::allocate(0x130));
    review.trigger = button;
    const auto *vtable = field<std::uintptr_t *>(button, 0);
    reinterpret_cast<void (*)(void *, void *, bool)>(vtable[0x168 / 8])(button, button_art, true);
    field<const ReviewClick **>(button, 0xA8) = &review_listener;
    const auto art = filter_menu::bounds(button, button);
    const auto anchor = filter_menu::bounds(side.icon, side.clip);
    filter_menu::move(button, (anchor.left + anchor.right - art.left - art.right) / 2,
                      (anchor.top + anchor.bottom - art.top - art.bottom) / 2);
  }
  side.extension = native<void *(*)(void *, int)>(0xE2E24C)(filter_menu::allocate(0x80), 4);
  field<unsigned char>(side.extension, 0x48) = 0;
  filter_menu::add(side.extension, side.background);
  filter_menu::dispose(layout);
  filter_menu::move(side.background, field<float>(side.background, 0x20),
                    field<float>(side.background, 0x24) - (upper ? local.bottom : local.top));
  side.slide(0);
  return true;
}

void attach_review_hud(void *hud) {
  native<void (*)(void *)>(0x1275A0)(hud);
  if (!has_review() || review_hud.hud) return;
  ReplayReviewHud next;
  next.hud = hud;
  if (!assemble_review_pane(next, 0) || !assemble_review_pane(next, 1)) {
    next.release();
    return;
  }
  review_hud = std::move(next);
  review_hud.controls.attach(hud);
  for (int i = 0; i < 2; ++i) {
    if (void *clock = review_hud.clock_root(i))
      review_hud.clock_y[i] = field<float>(clock, 0x24);
  }
  const auto &lower = review_hud.sides[0];
  const float inset = filter_menu::bounds(lower.icon, lower.clip).width() * 1.35f;
  for (auto &side : review_hud.sides) {
    filter_menu::move(side.label, field<float>(side.label, 0x20) - inset,
                      field<float>(side.label, 0x24));
    field<unsigned char>(side.icon, 0x08) = 0;
    if (void *badge = field<void *>(side.pane, 0x110))
      field<unsigned char>(badge, 0x08) = 0;
    native<void (*)(void *, void *, int)>(0xE2E4C4)(side.clip, side.extension, 0);
  }
  filter_menu::add(review_hud.sides[0].clip, review_hud.trigger);
  attach_strategy(review_hud);
}

void destroy_review_pane(void *pane) {
  if (pane == review_hud.sides[0].pane || pane == review_hud.sides[1].pane) {
    // Invalidate requests before releasing their native click targets.
    if (in_branch()) exit_branch(has_review());
    review_hud.release();
  }
  native<void (*)(void *)>(0x12F990)(pane);
}

}  // namespace

void update_review_hud(void *owner, float seconds) {
  if (!review_hud.hud) return;
  update_review_panels();
  auto &chart = review_hud.chart;
  chart.frame = &review_hud.frame;
  request_candidates(review_hud.expanded);
  if (!read_review_frame(owner, review_hud.frame)) return;
  chart.update(review_hud.hud);
  const auto &frame = review_hud.frame;
  const auto *point = frame.live ? &*frame.live : review_at(frame.points, frame.tick);
  update_strategy(review_hud, frame.live ? &*frame.live : nullptr, seconds);
  const int percent = point ? point->blue : -1;
  if (review_hud.blue == percent) return;
  review_hud.blue = percent;
  for (std::size_t side = 0; side < 2; ++side) {
    char caption[8] = "--%";
    if (percent >= 0)
      std::snprintf(caption, sizeof(caption), "%d%%", side == 0 ? percent : 100 - percent);
    const filter_menu::String value(caption);
    native<void (*)(void *, const filter_menu::String *, bool)>(0x0F5568)(
        review_hud.sides[side].label, &value, false);
  }
}
