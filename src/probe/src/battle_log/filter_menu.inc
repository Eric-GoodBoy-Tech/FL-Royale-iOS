// Included by the fixture after its pinned native-call helpers.
namespace filter_menu {

struct Rect {
  float left, top, right, bottom;
  float width() const { return right - left; }
  float height() const { return bottom - top; }
};

struct String {
  std::uint32_t flags;
  std::uint32_t size;
  union {
    const char *heap;
    char small[8];
  };
  explicit String(const char *text) { native<void (*)(String *, const char *)>(0xFE3840)(this, text); }
  ~String() { native<void (*)(String *)>(0xFE3724)(this); }
  String(const String &) = delete;
  String &operator=(const String &) = delete;
};

const String *translate(const char *key) {
  const String name(key);
  return native<const String *(*)(const String *)>(0x41C3C8)(&name);
}

std::string_view text(const String &value) {
  return {value.size < 8 ? value.small : value.heap, value.size};
}

std::string_view current_locale() {
  // The settings popup uses 0x41C660 to read the active locale record.
  // Its chooser uses 0x450900 to read the record's language code.
  void *locale = native<void *(*)()>(0x41C660)();
  if (!locale) return {};
  return text(*native<const String *(*)(void *)>(0x450900)(locale));
}

struct Option {
  battle_log::Choice value;
  const char *text_key;
  const char *battle_log::FilterCaptions::*caption;
};

constexpr std::array<Option, 6> kOptions{{
    {battle_log::Result::all, "TID_SHOW_ALL", nullptr},
    {battle_log::Result::wins, "TID_CASUAL_LOG_WINS", nullptr},
    {battle_log::Result::losses, "TID_LOSSES", nullptr},
    {battle_log::Result::draws, "TID_DRAW", nullptr},
    {battle_log::TimeOrder::recent_first, nullptr, &battle_log::FilterCaptions::recent},
    {battle_log::TimeOrder::oldest_first, nullptr, &battle_log::FilterCaptions::oldest},
}};
constexpr std::size_t kFirstTimeOption = 4;
constexpr float kPreferredTriggerScale = 1.25f;
constexpr float kFrameSideInset = 8;
constexpr float kFillTop = 8;
constexpr float kFillBottomInset = 12;
constexpr float kFirstHeadingTop = 14;

void *ui_file() { return reinterpret_cast<void *>(image + 0x15C1710); }

void *allocate(std::size_t size) {
  return native<void *(*)(std::size_t)>(0x116ACC4)(size);
}

void add(void *parent, void *child) {
  native<void (*)(void *, void *)>(0xE2E4BC)(parent, child);
}

void detach(void *view) {
  if (void *parent = field<void *>(view, 0x38)) {
    native<void (*)(void *, void *)>(0xE2E90C)(parent, view);
  }
}

void dispose(void *&view) {
  if (!view) return;
  const auto *vtable = field<std::uintptr_t *>(view, 0);
  reinterpret_cast<void (*)(void *)>(vtable[1])(view);
  view = nullptr;
}

Rect bounds(void *view, void *relative_to) {
  Rect rect{};
  native<void (*)(void *, void *, Rect *, bool)>(0xE1745C)(view, relative_to, &rect, false);
  return rect;
}

void move(void *view, float x, float y) {
  native<void (*)(void *, float, float)>(0xE173F8)(view, x, y);
}

void scale(void *view, float factor) {
  native<void (*)(void *, float)>(0xE17414)(view, factor);
}

void fit(void *view, Rect art, Rect target) {
  const float sx = target.width() / art.width();
  const float sy = target.height() / art.height();
  native<void (*)(void *, float)>(0xE17420)(view, sx);
  native<void (*)(void *, float)>(0xE17428)(view, sy);
  move(view, target.left - sx * art.left, target.top - sy * art.top);
}

void *text_field(void *clip, const char *name) {
  return native<void *(*)(void *, const char *)>(0xE1E1EC)(clip, name);
}

void set_text(void *label, const String &caption) {
  native<void (*)(void *, const String *, bool, bool, void *)>(0x0F51F0)(
      label, &caption, true, false, nullptr);
}

void *art(const char *name) {
  return native<void *(*)(void *, const char *)>(0xDDD514)(ui_file(), name);
}

class Menu {
 public:
  void install(void *popup, battle_log::Selection *selection) {
    popup_ = popup;
    selection_ = selection;
    root_ = field<void *>(popup, 0x90);
    void *battles_tab = field<void *>(popup, 0x260);
    // The stock battle log measures this marker before constructing its list.
    void *scroll_area = text_field(root_, "ScrollArea");
    if (!battles_tab || !scroll_area) return;

    const auto &captions = battle_log::filter_captions(current_locale());
    const String trigger_caption(captions.trigger);
    trigger_ = make_button(trigger_caption);
    if (!trigger_ || !build_panel(captions)) {
      destroy();
      os_log_error(OS_LOG_DEFAULT, "[battle-log] filter controls failed to bind to native art");
      return;
    }
    const Rect scroll = bounds(scroll_area, root_);
    const Rect tab = bounds(battles_tab, root_);
    const Rect button = bounds(trigger_, trigger_);
    const float button_space = scroll.right - tab.right - 10;
    if (button.width() <= 0 || button.height() <= 0 || tab.height() <= 0 ||
        scroll.width() <= 0 || scroll.height() <= 0 || button_space <= 0) {
      destroy();
      os_log_error(OS_LOG_DEFAULT, "[battle-log] filter layout has invalid native bounds");
      return;
    }
    const float button_scale = std::min({kPreferredTriggerScale, tab.height() / button.height(),
                                        button_space / button.width()});
    const float x = scroll.right - button.right * button_scale;
    const float y = (tab.top + tab.bottom - (button.top + button.bottom) * button_scale) / 2;
    scale(trigger_, button_scale);
    move(trigger_, x, y);
    add(root_, trigger_);

    const float panel_top = std::max(scroll.top, y + button.bottom * button_scale + 6);
    if (panel_top >= scroll.bottom) {
      destroy();
      os_log_error(OS_LOG_DEFAULT, "[battle-log] filter menu does not fit above the last row");
      return;
    }
    const float panel_scale = std::min({1.0f, scroll.width() / panel_width_,
                                       (scroll.bottom - panel_top) / panel_height_});
    scale(panel_, panel_scale);
    move(panel_, scroll.right - panel_width_ * panel_scale, panel_top);
    // Preserve the existing tab art as a section label. The container's
    // input traversal checks +0x48 before returning a picked child.
    for (const auto offset : {0x260, 0x268}) {
      if (void *tab = field<void *>(popup, offset)) field<unsigned char>(tab, 0x48) = 0;
    }
    os_log(OS_LOG_DEFAULT, "[battle-log] native filter and sort attached");
  }

  void destroy() {
    if (panel_) detach(panel_);
    dispose(done_);
    for (void *&item : items_) dispose(item);
    for (void *&heading : headings_) dispose(heading);
    for (void *&frame : frames_) dispose(frame);
    dispose(background_);
    dispose(panel_);
    dispose(trigger_);
  }

 private:
  struct Listener {
    using Callback = void (*)(Listener *, void *);
    const Callback *vtable;
    Menu *menu;
  };

  static void on_click(Listener *listener, void *button) { listener->menu->click(button); }
  // GameButton 0xE49EA8 invokes listener virtual +0x08(listener, button).
  static constexpr Listener::Callback kListenerVtable[]{nullptr, &on_click};

  // The pinned option row copies this libc++ callback, then owns its copy.
  using OptionCallback = std::function<void(int, int, bool)>;
  static_assert(sizeof(OptionCallback) == 0x20);

  void *make_button(const String &caption) {
    const String file("button_small_orange");
    const String empty("");
    // This export labels its text field "txt". The factory's optional
    // caption addresses the unrelated "Text" field.
    void *button = native<void *(*)(void *, const String *, Listener *, const String *)>(0x0F8B10)(
        ui_file(), &file, &listener_, &empty);
    if (!button) return nullptr;
    void *clip = field<void *>(button, 0x80);
    void *label = clip ? text_field(clip, "txt") : nullptr;
    if (!label) {
      dispose(button);
      return nullptr;
    }
    set_text(label, caption);
    return button;
  }

  bool add_heading(std::size_t group, const char *text_key, float &y) {
    void *&heading = headings_[group];
    heading = art("filter_menu_item_top");
    if (!heading) return false;
    void *label = text_field(heading, "TID_CARD_FILTERING_TITLE");
    if (!label) return false;
    set_text(label, *translate(text_key));
    field<unsigned char>(heading, 0x48) = 0;
    const Rect rect = bounds(heading, heading);
    if (rect.width() <= 0 || rect.height() <= 0) return false;
    fit(heading, rect, {kFrameSideInset, y, panel_width_ - kFrameSideInset, y + rect.height()});
    y += rect.height();
    add(panel_, heading);
    return true;
  }

  bool build_panel(const battle_log::FilterCaptions &captions) {
    panel_ = native<void *(*)(void *, int)>(0xE2E24C)(allocate(0x80), 4);
    field<unsigned char>(panel_, 0x48) = 1;
    background_ = art("consumables_menu_bg");
    if (!background_) return false;
    field<unsigned char>(background_, 0x48) = 0;
    add(panel_, background_);
    frames_ = {art("filter_menu_frame_top"), art("filter_menu_frame_middle"),
               art("filter_menu_frame_bottom")};
    for (void *frame : frames_) {
      if (!frame) return false;
      field<unsigned char>(frame, 0x48) = 0;
    }
    // The stock card filter uses this text field to size a separate scroller.
    // Exclude the marker's 340 x 472 rectangle from the cap's visual bounds.
    if (void *marker = text_field(frames_[0], "scroll_area")) {
      field<unsigned char>(marker, 0x8) = 0;
    }

    const Rect top = bounds(frames_[0], frames_[0]);
    const Rect middle = bounds(frames_[1], frames_[1]);
    const Rect bottom = bounds(frames_[2], frames_[2]);
    const Rect fill = bounds(background_, panel_);
    if (middle.width() <= 2 * kFrameSideInset || middle.height() <= 0 ||
        fill.width() <= 0 || fill.height() <= 0) return false;
    panel_width_ = std::max({top.width(), middle.width(), bottom.width()});
    move(frames_[0], (panel_width_ - top.width()) / 2 - top.left, -top.top);
    float item_y = kFirstHeadingTop;
    if (!add_heading(0, "TID_BUTTON_RESULTS", item_y)) return false;
    const OptionCallback on_option = [this](int id, int, bool checked) { select(id - 1, checked); };
    using ConstructOption = void *(*)(void *, bool, bool, int, int, bool, const OptionCallback *);
    const auto construct_option = native<ConstructOption>(0x1E34FC);
    const auto set_caption = native<void (*)(void *, const String *)>(0x1E38B4);
    for (std::size_t i = 0; i < items_.size(); ++i) {
      if (i == kFirstTimeOption && !add_heading(1, "TID_SOCIAL_SORT_TITLE", item_y)) return false;
      const Option &option = kOptions[i];
      // Positive IDs let the row report both selecting and re-clicking an option.
      void *&item = items_[i];
      item = construct_option(allocate(0x130), false, false, static_cast<int>(i) + 1,
                              0, selection_->is(option.value), &on_option);
      if (!field<void *>(item, 0x110)) return false;
      if (option.text_key) {
        set_caption(item, translate(option.text_key));
      } else {
        const String caption(captions.*option.caption);
        set_caption(item, &caption);
      }
      const Rect item_rect = bounds(item, item);
      if (item_rect.width() <= 0 || item_rect.height() <= 0) return false;
      fit(item, item_rect, {kFrameSideInset, item_y, panel_width_ - kFrameSideInset, item_y + item_rect.height()});
      item_y += item_rect.height();
      add(panel_, item);
    }
    const float middle_scale = (item_y - top.height()) / middle.height();
    native<void (*)(void *, float)>(0xE17428)(frames_[1], middle_scale);
    move(frames_[1], (panel_width_ - middle.width()) / 2 - middle.left,
         top.height() - middle.top * middle_scale);
    const float bottom_y = item_y - bottom.top;
    move(frames_[2], (panel_width_ - bottom.width()) / 2 - bottom.left, bottom_y);
    panel_height_ = item_y + bottom.height();

    const float fill_bottom = panel_height_ - kFillBottomInset;
    // This backing is authored 15% wider than the card-filter frame.
    // Fit both axes to the bezel, using its inner edges to cover the cards.
    fit(background_, fill, {kFrameSideInset, kFillTop,
                            panel_width_ - kFrameSideInset, fill_bottom});

    done_ = make_button(*translate("TID_BUTTON_OK"));
    if (!done_) return false;
    const Rect done = bounds(done_, done_);
    const float footer_space = fill_bottom - item_y - 12;
    if (done.height() <= 0 || footer_space <= 0) return false;
    const float done_scale = std::min(1.0f, footer_space / done.height());
    scale(done_, done_scale);
    move(done_, (panel_width_ - (done.left + done.right) * done_scale) / 2,
         (item_y + fill_bottom - (done.top + done.bottom) * done_scale) / 2);
    add(panel_, done_);
    for (void *frame : frames_) add(panel_, frame);
    return true;
  }

  void select(std::size_t index, bool checked) {
    const bool changed = checked && selection_->choose(kOptions[index].value);
    // Both groups are single-select, so re-clicking a selection restores its check.
    const auto set_checked = native<void (*)(void *, bool)>(0x1E3824);
    for (std::size_t i = 0; i < items_.size(); ++i) {
      set_checked(items_[i], selection_->is(kOptions[i].value));
    }
    if (changed) native<void (*)(void *)>(0x1C33A0)(popup_);
  }

  void click(void *button) {
    if (button == done_) {
      // Detaching cancels the stage capture. The button stays alive until
      // the log closes, including while its native callback is returning.
      detach(panel_);
      return;
    }
    if (button == trigger_) {
      if (field<void *>(panel_, 0x38)) detach(panel_);
      else add(root_, panel_);
    }
  }

  Listener listener_{kListenerVtable, this};
  void *popup_ = nullptr;
  void *root_ = nullptr;
  battle_log::Selection *selection_ = nullptr;
  void *trigger_ = nullptr;
  void *done_ = nullptr;
  void *panel_ = nullptr;
  void *background_ = nullptr;
  float panel_width_ = 0;
  float panel_height_ = 0;
  std::array<void *, 3> frames_{};
  std::array<void *, 2> headings_{};
  std::array<void *, kOptions.size()> items_{};
};

}  // namespace filter_menu
