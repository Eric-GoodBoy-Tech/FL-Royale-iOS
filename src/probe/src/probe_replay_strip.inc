// One gesture owner for the upper pane. A group is addressed by the original
// comparison tick; where it happens to be drawn is never a seek target.
struct ReplayStrip : ReviewHit {
  using Clock = ReplayChart::Clock;
  struct Group {
    StrategyTile pair[2];
    int tick = -1;
    float position = 0, opacity = 0;
    bool used = false;
  };
  Group pool[5]{};
  ReviewNavigation nav;
  ReviewHit decoration;
  void *brush = nullptr;
  float pitch = 0, origin = 0, cursor = 0, destination = 0;
  int finger = -1, pressed = -1, direction = 0;
  int selected = -1, landed = -1;
  bool pending = false;
  bool dragging = false;
  float velocity = 0;
  Clock::time_point last{}, motion{}, resume{};
  // Keep the hit surface full height. The panel and its contents share
  // the visible tray budget, including headroom for evolution ornaments.
  // The bottom bevel occupies the last part of the native red tray.
  float panel_center() const { return -height*.04f; }
  float content_center() const { return panel_center()+height*.009f; }
  int size() const { return int(nav.entries.size()); }
  float limit(float p) const {
    return size() <= 3 ? (size()-1)*.5f : std::clamp(p, 1.f, float(size()-2));
  }
  float local(void *event) const {
    float x, y;
    native<void (*)(void *, float, float, float *, float *)>(0xE1762C)(
        node, field<float>(event, 0x34), field<float>(event, 0x38), &x, &y);
    return x/pitch;
  }
  int adjacent(const ReviewFrame &f, int dir) const {
    const int tick = selected >= 0 ? selected : f.tick;
    for (int j = 0; j < size(); ++j) {
      const int t = f.points[nav.entries[dir > 0 ? j : size()-1-j]].tick;
      if (dir*(t-tick) > 0) return t;
    }
    return -1;
  }
  void select_group(int tick) {
    selected = tick;
    landed = -1;
    pending = tick >= 0;
  }
  void sync_selection(int tick, bool playing) {
    if (selected < 0) return;
    // The native seek leaves one simulation step in the accumulator.
    // Anchor to the first world observation after the owner update.
    if (landed < 0) landed = tick;
    if (playing || tick != landed) select_group(-1);
  }
  void follow() {
    select_group(-1);
    finger = pressed = -1;
    dragging = false;
    resume = {};
  }
  void release() {
    for (auto &g : pool) for (auto &tile : g.pair) tile.release();
    if (brush) { filter_menu::detach(brush); filter_menu::dispose(brush); }
    decoration.release();
    ReviewHit::release();
  }

  static bool down(void *, void *);
  static bool move(void *, void *);
  static bool up(void *, void *);
  static void cancel(void *, int);
  static bool draw(void *, const float *, const unsigned char *, unsigned, float);

  void attach(void *parent, float w, float h, StrategyLayout &layout) {
    ReviewHit::attach(parent, w, h, -1, true);
    methods[0x110/8] = reinterpret_cast<std::uintptr_t>(&down);
    methods[0x118/8] = reinterpret_cast<std::uintptr_t>(&move);
    methods[0x120/8] = reinterpret_cast<std::uintptr_t>(&up);
    methods[0x128/8] = reinterpret_cast<std::uintptr_t>(&cancel);
    // Native draw receives the parent transform. Put all decoration inside
    // the strip, as the first sibling of the portraits, in their local space.
    decoration.attach(node, w, h, -1, false);
    field<unsigned char>(decoration.node, 8) = 1;
    decoration.methods[0x10/8] = reinterpret_cast<std::uintptr_t>(&draw);
    pitch = w / 3.62f;
    for (auto &g : pool) for (auto &tile : g.pair)
      tile.attach(node, pitch*.30f, height*.663f, -1, false, layout);
    brush = filter_menu::art("black_rect");
    if (brush) {
      field<unsigned char>(brush, 8) = 0;
      filter_menu::add(decoration.node, brush);
    }
  }

  void update(const ReviewFrame &f, void *hand, const char *wait, const char *skill) {
    const auto now = Clock::now();
    const float dt = last == Clock::time_point{} ? 1 : std::chrono::duration<float>(now-last).count();
    last = now;
    const float blend = 1 - std::exp(-24.f*dt);
    if (finger < 0) {
      if (now < resume) {
        cursor += (destination-cursor)*blend;
      } else {
        // Keep the chosen comparison in the partition it was tapped in.
        // Reprojecting at the rounded seek time can merge it with a neighbor.
        if (selected < 0) nav.project(f, f.tick);
        const float target = limit(nav.position(f, selected >= 0 ? selected : f.tick));
        // A split or merge can renumber the visible groups. Preserve the
        // screen position of the closest surviving portrait before easing.
        float nearest = 2.f;
        for (const auto &g : pool) if (g.used && std::abs(g.position) < nearest) {
          for (int j = 0; j < size(); ++j) if (f.points[nav.entries[j]].tick == g.tick) {
            nearest = std::abs(g.position);
            cursor = j-g.position;
            break;
          }
        }
        if (nearest == 2.f) cursor = target;
        cursor = limit(cursor + (target-cursor)*blend);
      }
    }
    field<unsigned char>(node, 8) = size() > 0;
    if (!size()) return;
    // Keep surviving groups on their existing display nodes through a split
    // or merge. Only rebind the two historical portraits on entry.
    for (auto &g : pool) g.used = false;
    const int mid = int(std::round(cursor));
    auto visible = [&](int j) { return j >= 0 && j < size() && std::abs(j-cursor) < 1.96f; };
    for (int j = mid-2; j <= mid+2; ++j) if (visible(j))
      for (auto &g : pool) if (g.tick == f.points[nav.entries[j]].tick) g.used = true;
    for (int j = mid-2; j <= mid+2; ++j) if (visible(j)) {
      const int i = nav.entries[j], tick = f.points[i].tick;
      Group *slot = nullptr;
      for (auto &g : pool) if (g.tick == tick) slot = &g;
      if (!slot) {
        for (auto &g : pool) if (!g.used) { slot = &g; break; }
        if (!slot) continue;
        slot->used = true;
        slot->tick = tick;
        slot->opacity = 0;
        for (int k = 0; k < 2; ++k)
          slot->pair[k].historical(hand, f.points[i+1].prior_pair[k], wait, skill);
      }
      auto &g = *slot;
      for (auto &tile : g.pair)
        if (tile.portrait && hand)
          native<void (*)(void *, void *)>(0x136078)(tile.portrait, field<void *>(hand, 0x290));
      g.position = j-cursor;
      g.opacity += (1-g.opacity)*blend;
      // Fade the whole group before its outer edge crosses the tray.
      const float fade = width/(2*pitch) - 1.5f;
      const float alpha = g.opacity*std::clamp((1+fade-std::abs(g.position))/fade, 0.f, 1.f);
      for (int k = 0; k < 2; ++k) {
        auto &tile = g.pair[k];
        tile.select(0);
        field<unsigned char>(tile.node, 8) = alpha > .01f;
        field<unsigned char>(tile.node, 0xC) = int(255*alpha);
        filter_menu::move(tile.node, pitch*(g.position+(k ? .247f : -.247f)), content_center());
      }
    }
    for (auto &g : pool) if (!g.used)
      for (auto &tile : g.pair) field<unsigned char>(tile.node, 8) = 0;
  }
};
