// Only the strip asks for a synthetic checkpoint. The player owns the real
// table and every packet in it. Lend the selector a copy for one call only.
struct StripCheckpoint {
  struct Entry {
    int tick;
    unsigned reserved;
    void *packet;
  };
  static_assert(sizeof(Entry) == 16);
  std::vector<Entry> table;
  void *owned = nullptr;

  StripCheckpoint() = default;
  StripCheckpoint(const StripCheckpoint &) = delete;
  StripCheckpoint &operator=(const StripCheckpoint &) = delete;
  ~StripCheckpoint() {
    if (owned) native<void (*)(void *)>(0x70ECC0)(owned);
  }

  bool prepare(void *ctrl, int target) {
    const int count = native<int (*)(void *)>(0x40EAE8)(ctrl);
    const auto at = native<int (*)(void *, int)>(0x40EB14);
    if (count <= 0 || target < 0 || target > at(ctrl, count - 1)) return false;
    int i = count - 1;
    while (i >= 0 && at(ctrl, i) > target) --i;
    if (i < 0) return false;
    auto *entries = field<void *>(ctrl, 0x170);
    if (!entries) return false;
    const int anchor = at(ctrl, i);
    void *packet = field<void *>(entries, sizeof(Entry) * i + 8);
    if (!packet || anchor < 0) return false;
    if (anchor == target) return true;
    owned = advance_replay_packet(packet, anchor, target);
    if (!owned) return false;
    table.resize(count);
    std::memcpy(table.data(), entries, table.size() * sizeof(Entry));
    table[i].tick = target;
    table[i].packet = owned;
    return true;
  }

  static void seek(void *ctrl, int target, StripCheckpoint *checkpoint) {
    auto &entries = field<void *>(ctrl, 0x170);
    auto *original = entries;
    if (checkpoint && checkpoint->owned) entries = checkpoint->table.data();
    native<void (*)(void *, int)>(0x40C65C)(ctrl, target);
    if (checkpoint && checkpoint->owned) entries = original;
  }
};
