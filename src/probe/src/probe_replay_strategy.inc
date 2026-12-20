struct ReviewHit {
  using Rect = filter_menu::Rect;
  void *node = nullptr;
  float width = 0, height = 0;
  int index = -1;
  std::array<std::uintptr_t, 44> methods{};
  static ReviewHit &get(void *node) { return *field<ReviewHit *>(node, 0x80); }
  static bool down(void *, void *);

  void release() {
    if (!node) return;
    filter_menu::detach(node);
    filter_menu::dispose(node);
  }

  void attach(void *parent, float w, float h, int id, bool interactive) {
    width = w;
    height = h;
    index = id;
    node = native<void *(*)(void *, int)>(0xE2E24C)(filter_menu::allocate(0x88), 3);
    field<ReviewHit *>(node, 0x80) = this;
    auto &table = field<std::uintptr_t *>(node, 0);
    std::copy_n(table, methods.size(), methods.begin());
    if (interactive) {
      methods[0x110 / 8] = reinterpret_cast<std::uintptr_t>(&down);
      auto *hit = static_cast<Rect *>(filter_menu::allocate(sizeof(Rect)));
      *hit = {-w/2, -h/2, w/2, h/2};
      native<void (*)(void *, Rect *)>(0xE2F3BC)(node, hit);
    }
    table = methods.data();
    field<unsigned char>(node, 0x48) = interactive;
    field<unsigned char>(node, 8) = 0;
    filter_menu::add(parent, node);
  }
};

// One reference for the live candidates. The art and the number fields are
// measured before any match data is bound.
struct StrategyLayout {
  float aspect = 0;
  int font = 0;
  float scale = 0, x = 0, y = 0;
};

// Each candidate owns a display-only replay card, even for repeated slots.
struct StrategyTile : ReviewHit {
  void *label = nullptr, *action = nullptr, *portrait = nullptr;
  void *base = nullptr, *highlight = nullptr;
  void *skill_button = nullptr;
  int skill_id = 0;
  bool skill_visible = false;
  std::string action_caption;
  Rect base_art{}, glow_art{};
  Rect slot_rect{};
  bool frame_ready = false;
  int percent = -1;

  // E3537C walks up from the parent. Passing the child as its own
  // reference includes the entire HUD transform. Measure in this tile.
  Rect measure(void *child) const {
    filter_menu::move(child, 0, 0);
    filter_menu::scale(child, 1);
    return filter_menu::bounds(child, node);
  }

  void release() {
    for (void **item : {&label, &action, &portrait, &base, &highlight, &skill_button}) if (*item) {
      filter_menu::detach(*item);
      filter_menu::dispose(*item);
    }
    ReviewHit::release();
  }

  void *make_label(const char *name) {
    void *layout = filter_menu::art(name);
    if (!layout) return nullptr;
    void *text = filter_menu::text_field(layout, "txt");
    if (text) {
      filter_menu::add(node, text);
      field<unsigned char>(text, 8) = 0;
      field<unsigned char>(text, 0x48) = 0;
    }
    filter_menu::dispose(layout);
    return text;
  }

  void *make_frame(const char *name, Rect &art) {
    void *clip = filter_menu::art(name);
    if (clip) {
      filter_menu::add(node, clip);
      field<unsigned char>(clip, 0x48) = 0;
      art = measure(clip);
      field<unsigned char>(clip, 8) = 0;
    }
    return clip;
  }

  void attach(void *parent, float w, float h, int id, bool interactive, StrategyLayout &layout) {
    ReviewHit::attach(parent, w, h, id, interactive);
    if (layout.aspect <= 0) {
      Rect normal{};
      if (void *ref = make_frame("card_item_frame", normal)) {
        if (normal.width() > 0 && normal.height() > 0)
          layout.aspect = normal.width() / normal.height();
        filter_menu::detach(ref);
        filter_menu::dispose(ref);
      }
      if (layout.aspect <= 0) layout.aspect = .8f;
    }
    const float dx = std::min(h * .39f * layout.aspect, w * (interactive ? .195f : .46f));
    const float dy = dx / layout.aspect;
    const float cx = interactive ? -w * .245f : 0;
    slot_rect = {cx-dx, -dy, cx+dx, dy};
    if (interactive) highlight = make_frame("card_frame_glow_gold", glow_art);
    base = make_frame("card_frame_gold", base_art);
    if (interactive) label = make_label("button_small_orange");
    action = make_label("button_small_square_orange");
    if (!label) return;
    // A wide centered field fits the full range. Share its native font size,
    // transform and baseline. No sizing or layout calls on a value change.
    if (!layout.font) {
      const filter_menu::String sample("100%");
      native<void (*)(void *, const filter_menu::String *, bool)>(0x0F5568)(label, &sample, false);
      const Rect box = measure(label);
      if (box.width() > 0 && box.height() > 0) {
        layout.font = field<short>(label, 0xB0);
        // The button field includes empty side margins. Constrain the actual
        // 100% glyph run, while preserving a single scale for all three fields.
        const float ink = native<float (*)(void *)>(0xE46CE4)(label);
        const float nominal = std::min(width * .49f / box.width(), height * .39f / box.height());
        layout.scale = ink > 0 ? std::min(nominal * 1.4f, width * .49f / ink) : nominal;
        layout.x = width * .235f - (box.left + box.right) * layout.scale / 2;
        layout.y = -(box.top + box.bottom) * layout.scale / 2;
      }
    }
    if (layout.font > 0) {
      native<void (*)(void *, int)>(0xE46ABC)(label, layout.font);
      filter_menu::scale(label, layout.scale);
      filter_menu::move(label, layout.x, layout.y);
    }
  }

  bool fit_frame(void *clip, Rect &art, Rect card, float pad) {
    if (!clip) return true;
    if (art.width() <= 0 || art.height() <= 0) art = measure(clip);
    if (art.width() <= 0 || art.height() <= 0) return false;
    filter_menu::fit(clip, art, {card.left-pad, card.top-pad, card.right+pad, card.bottom+pad});
    return true;
  }

  // Mirror the battle button art binding at 10F2C0..10F524. Keep only
  // the Ready clip. Its parent animation and live cast listener belong to play.
  void bind_skill(void *player, const ReviewMove &move, void *character = nullptr) {
    skill_visible = false;
    if (skill_button) field<unsigned char>(skill_button, 8) = 0;
    if (!character && (!player || !move.skill() || move.form < 1 || move.form > 2)) return;
    if (!skill_button || skill_id != move.card) {
      if (!character) {
        auto *controller = field<void *>(player, 0x3A0 + (move.form - 1) * 8);
        if (!controller || field<void *>(controller, 0x20) != player) return;
        auto *data = field<void *>(controller, 0x18);
        character = field<void *>(controller, 0x90);
        if (!data || field<int>(data, 0x40) != move.card || !character) return;
      }
      if (!player && !probe_process_range_is_readable(character, 0x718)) return;
      auto *ability = field<void *>(character, 0x710);
      if (!player && !probe_process_range_is_readable(ability, 0xb8)) return;
      if (!ability || field<std::uintptr_t>(ability, 0) != image + 0x1408830) return;
      using GetString = const filter_menu::String *(*)(void *);
      auto **table = field<GetString *>(ability, 0);
      auto *file = table[0x60/8](ability);
      auto *icon = table[0x68/8](ability);
      if (!file || !icon || !file->size || !icon->size) return;
      const auto load = native<void *(*)(const void *, const filter_menu::String *)>(0x0F4394);
      const auto child = native<void *(*)(void *, const char *)>(0xE1DF94);
      const filter_menu::String name("ability_ingame_button");
      void *root = load(reinterpret_cast<void *>(image + 0x15C1720), &name);
      if (!root) return;
      // The appear frame adds a white flash to the entire states clip.
      // Resolve its resting transform before detaching it from the timeline.
      const auto show = native<void (*)(void *, const char *)>(0xE1D4A0);
      show(root, "loop");
      void *states = child(root, "states");
      if (states) show(states, "available");
      void *holder = states ? child(states, "icon_ability") : nullptr;
      void *art = holder ? load(file, icon) : nullptr;
      if (!art) { filter_menu::dispose(root); return; }
      filter_menu::add(holder, art);
      if (auto *charge = child(states, "charge")) field<unsigned char>(charge, 8) = 0;
      if (auto *count = child(states, "elixir_count"))
        native<void (*)(void *, const char *, int, bool)>(0xE1E49C)(count, "count", move.cost, false);
      filter_menu::add(node, states);
      filter_menu::dispose(root);
      field<unsigned char>(states, 0x48) = 0;
      const auto box = measure(states);
      if (box.width() <= 0 || box.height() <= 0) {
        filter_menu::detach(states);
        filter_menu::dispose(states);
        return;
      }
      if (skill_button) {
        filter_menu::detach(skill_button);
        filter_menu::dispose(skill_button);
      }
      skill_button = states;
      skill_id = move.card;
      const float scale = std::min(slot_rect.width()/box.width(), slot_rect.height()/box.height());
      filter_menu::scale(states, scale);
      filter_menu::move(states, (slot_rect.left + slot_rect.right - (box.left + box.right)*scale)/2,
                        -(box.top + box.bottom)*scale/2);
    }
    skill_visible = true;
    field<unsigned char>(skill_button, 8) = 1;
  }

  void prepare_portrait(void *hand, void *player) {
    if (!portrait) {
      portrait = filter_menu::allocate(0x3A8);
      native<void (*)(void *, void *, void *, int)>(0x133D48)(
          portrait, field<void *>(hand, 0x358), player, 0);
      field<int>(portrait, 0x2A0) = 2;
      auto *table = field<std::uintptr_t *>(portrait, 0);
      using Size = float (*)(void *);
      const float w = reinterpret_cast<Size>(table[12])(portrait);
      const float h = reinterpret_cast<Size>(table[13])(portrait);
      // Only the ordinary face determines the footprint. Decorative peaks
      // and the elixir badge extend beyond it.
      const float scale = std::min(slot_rect.height() / h, slot_rect.width() / w);
      const float cx = (slot_rect.left + slot_rect.right) * .5f;
      field<float>(portrait, 0x2C4) = scale;
      native<void (*)(void *, float, float, float, float)>(0x135E9C)(portrait, cx, 0, w, h);
      field<unsigned char>(portrait, 0x48) = 0;
      filter_menu::add(node, portrait);
    }
    native<void (*)(void *, void *)>(0x136078)(portrait, player);
  }

  // Controller telemetry can name the character directly, or identify its
  // spell for a derived hero. Match native 2549C8 and 6255B0 before reading
  // the character's ability. Historical entries never consult the live hand.
  static void *historical_caster(void *data, int id) {
    switch (id / 1000000) {
      case 34: case 35:
        return data;
      case 26: case 27:
        data = native<void *(*)(void *, int)>(0x553F18)(data, 2);
        if (!data) return nullptr;
        [[fallthrough]];
      case 203:
        if (auto *caster = native<void *(*)(void *)>(0x554E88)(data)) return caster;
        return native<void *(*)(void *)>(0x4CF14C)(data);
      default:
        return nullptr;
    }
  }

  // The hand supplies HUD dependencies only. Bind the same native display
  // descriptor as 133F98, without reading or mutating today's hand slots.
  void historical(void *hand, ReviewPortrait art, const char *wait, const char *skill) {
    if (portrait) field<unsigned char>(portrait, 8) = 0;
    if (skill_button) field<unsigned char>(skill_button, 8) = 0;
    skill_visible = false;
    title(art.identity ? "" : wait, -1);
    if (!art.identity) return;
    void *holder = *reinterpret_cast<void **>(image + 0x15BF2F8);
    void *context = holder ? field<void *>(holder, 0x20) : nullptr;
    if (!context) return;
    const int id = std::abs(art.identity);
    void *data = native<void *(*)(void *, int, int)>(0x507BFC)(context, id, 1);
    if (!data || field<int>(data, 0x40) != id) return;
    if (art.identity < 0) {
      ReviewMove move{};
      move.card = id;
      move.cost = int(art.parameter);
      bind_skill(nullptr, move, historical_caster(data, id));
      if (!skill_visible) title(skill, -1);
      return;
    }
    auto *player = hand ? field<void *>(hand, 0x290) : nullptr;
    if (!player) return;
    prepare_portrait(hand, player);
    filter_menu::scale(portrait, field<float>(portrait, 0x2C4));
    struct Descriptor { void *card, *secondary; std::uint32_t packed; };
    const Descriptor descriptor{data, nullptr, art.parameter};
    native<void (*)(void *, const Descriptor *)>(0x110044)(portrait, &descriptor);
    // 134220 binds the evolution diamonds separately. The live HUD reads
    // current progress from the player. Here the recorded ordinal is 1-based.
    if (native<bool (*)(void *)>(0x110310)(portrait)) {
      const int ordinal = (art.parameter >> 7) & 7;
      auto *face = static_cast<unsigned char *>(portrait) + 0x130;
      auto *table = field<std::uintptr_t *>(face, 0);
      reinterpret_cast<void (*)(void *, int, int)>(table[3])(face, std::max(0, ordinal-1), 0);
    }
    native<void (*)(void *, int)>(0x11031C)(portrait, int(art.parameter >> 28));
    field<unsigned char>(portrait, 0x48) = 0;
    field<unsigned char>(portrait, 8) = 1;
  }

  void bind(void *hand, const ReviewMove &move, float seconds) {
    const int slot = move.slot;
    void *player = hand ? field<void *>(hand, 0x290) : nullptr;
    bind_skill(player, move);
    void *spell = player && slot >= 0 ? native<void *(*)(void *, int)>(0x625678)(player, slot) : nullptr;
    if (!spell) {
      if (portrait) field<unsigned char>(portrait, 8) = 0;
      return;
    }
    // Mirror 12DC48..12DD04. Bind to the current player on every refresh,
    // since the replay controller may have restored a different world.
    prepare_portrait(hand, player);
    const int elixir = native<int (*)(void *)>(0x62894C)(player);
    native<void (*)(void *, float, int, void *, int, int, int)>(0x1346A8)(
        portrait, seconds, elixir, spell, slot, 0, 1);
    field<unsigned char>(portrait, 8) = 1;
  }

  void select(int glow) {
    // A wait can be the first candidate before any portrait has been created.
    if (!frame_ready) {
      const float unit = std::min(slot_rect.width(), slot_rect.height());
      frame_ready = fit_frame(base, base_art, slot_rect, unit * .032f) &&
                    fit_frame(highlight, glow_art, slot_rect, unit * .12f);
    }
    if (base) {
      field<unsigned char>(base, 8) = !skill_visible && frame_ready;
      field<unsigned char>(base, 0xC) = 160 + glow * 95 / 255;
    }
    if (highlight) {
      field<unsigned char>(highlight, 8) = glow != 0 && frame_ready;
      field<unsigned char>(highlight, 0xC) = glow;
    }
  }

  void title(const char *kind, int value) {
    if (label && value != percent) {
      percent = value;
      const filter_menu::String digits((std::to_string(value) + "%").c_str());
      native<void (*)(void *, const filter_menu::String *)>(0xE46B10)(label, &digits);
      field<unsigned char>(label, 8) = 1;
    }
    if (!action) return;
    field<unsigned char>(action, 8) = *kind != 0;
    if (!*kind || action_caption == kind) return;
    const filter_menu::String name(kind);
    native<void (*)(void *, const filter_menu::String *, bool)>(0x0F5568)(action, &name, false);
    const auto rect = measure(action);
    if (rect.width() <= 0 || rect.height() <= 0) { action_caption.clear(); return; }
    action_caption = kind;
    const float scale = std::min(slot_rect.width() * .9f / rect.width(), height * .36f / rect.height());
    filter_menu::scale(action, scale);
    filter_menu::move(action, (slot_rect.left + slot_rect.right - (rect.left + rect.right)*scale)/2,
                      -(rect.top + rect.bottom) * scale / 2);
  }

};

struct BranchButton {
  void *node = nullptr, *label = nullptr;
  std::string caption;

  void release() {
    if (!node) return;
    field<void *>(node, 0xA8) = nullptr;
    filter_menu::detach(node);
    filter_menu::dispose(node);
  }

  void attach(void *parent, filter_menu::Rect rect, const void *listener) {
    void *art = filter_menu::art("button_small_square_orange");
    if (!art) return;
    label = filter_menu::text_field(art, "txt");
    node = native<void *(*)(void *)>(0x0F84F4)(filter_menu::allocate(0x130));
    auto *table = field<std::uintptr_t *>(node, 0);
    reinterpret_cast<void (*)(void *, void *, bool)>(table[0x168 / 8])(node, art, true);
    const auto box = filter_menu::bounds(node, node);
    if (box.width() > 0 && box.height() > 0) {
      const float scale = std::min(rect.width()/box.width(), rect.height()/box.height());
      filter_menu::scale(node, scale);
      filter_menu::move(art, field<float>(art, 0x20)-(box.left+box.right)/2,
                        field<float>(art, 0x24)-(box.top+box.bottom)/2);
    }
    field<const void *>(node, 0xA8) = listener;
    field<unsigned char>(node, 8) = 0;
    filter_menu::add(parent, node);
  }

  void title(const std::string &value) {
    if (!label || value == caption) return;
    caption = value;
    filter_menu::set_text(label, filter_menu::String(value.c_str()));
  }
};

struct DeploymentPreview {
  void *effect = nullptr;
  void *source = nullptr;
  void *arena = nullptr;
  int form = -1;
  ReviewHit hit;

  void clear() {
    if (effect) {
      // The preview owns scene markers as well as display objects.
      if (auto *presenter = native<void *(*)()>(0x368500)();
          presenter && native<void *(*)(void *)>(0x136080)(presenter) == arena)
        reinterpret_cast<void (*)(void *)>(field<std::uintptr_t *>(effect, 0)[19])(effect);
      filter_menu::dispose(effect);
    }
    if (hit.node) field<unsigned char>(hit.node, 8) = 0;
    source = arena = nullptr;
  }

  void update(void *card, const ReviewMove *move, float seconds) {
    if (!move || !card || move->slot < 0) { clear(); return; }
    void *presenter = native<void *(*)()>(0x368500)();
    void *map = presenter ? native<void *(*)(void *)>(0x136080)(presenter) : nullptr;
    auto *spell = field<void *>(card, 0x290);
    auto *descriptor = static_cast<char *>(card) + 0x260;
    if (!map || !spell || !native<void *(*)(void *)>(0xB26A4)(descriptor)) { clear(); return; }
    auto *data = native<char *(*)(void *)>(0x555E88)(descriptor);
    if (!data) { clear(); return; }
    // 1353EC creates the per-spell preview. Keep it separate from the live
    // card drag state. The policy supplies already-resolved world coordinates.
    const bool creating = arena != map || source != data || form != move->form;
    if (creating) {
      clear();
      effect = native<void *(*)(void *, void *)>(0x12E174)(data + 0x1A8, field<void *>(card, 0x358));
      if (!effect) return;
      arena = map;
      source = data;
      form = move->form;
      auto *table = field<std::uintptr_t *>(effect, 0);
      reinterpret_cast<void (*)(void *, void *, int, void *, void *)>(table[2])(
          effect, descriptor, field<int>(card, 0x298), arena, native<void *(*)(void *)>(0x61D7D8)(spell));
    }
    auto *table = field<std::uintptr_t *>(effect, 0);
    // Match the stock drag update order, without entering command submission.
    reinterpret_cast<void (*)(void *, float)>(table[13])(effect, seconds);
    if (native<bool (*)(void *)>(0xCEB84)(map))
      reinterpret_cast<void (*)(void *, float)>(table[3])(effect, 1.f);
    reinterpret_cast<void (*)(void *, int, int)>(table[4])(effect, move->x, move->y);
    reinterpret_cast<void (*)(void *, int, int, void *, bool)>(table[12])(
        effect, move->x, move->y, arena, false);
    if (!hit.node) return;
    float x, y, lx, ly;
    native<void (*)(void *, int, int, float *, float *)>(0xCD98C)(arena, move->x, move->y, &x, &y);
    native<void (*)(void *, float, float, float *, float *)>(0xE1762C)(
        field<void *>(hit.node, 0x38), x, y, &lx, &ly);
    if (creating)
      os_log(OS_LOG_DEFAULT, "Review deployment preview initialized slot=%d screen=(%.1f, %.1f)",
             move->slot, x, y);
    filter_menu::move(hit.node, lx, ly);
    field<unsigned char>(hit.node, 8) = 1;
  }
};
