#pragma once

#include "sound.hpp"

#include <plainroot/toolkit/toolkit.h>
#include <plainroot/notifications/ui.h>
#include <plainroot/notifications/client.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace plainroot::notifications {

inline constexpr const char *domain = "plainroot-notifications";
inline constexpr size_t maximum_actions = PLAINROOT_NOTIFICATION_ACTION_LIMIT_V1;
const char *tr(const char *text);

struct Icon {
  uint32_t width;
  uint32_t height;
  std::vector<uint8_t> rgba;
};

struct Action {
  std::string key;
  std::string label;
};

struct Placement {
  int32_t x;
  int32_t y;
};

std::shared_ptr<const Icon> load_icon(const char *source);
std::shared_ptr<const Icon> load_desktop_entry_icon(const char *id);
std::shared_ptr<const Icon> copy_icon(uint32_t width, uint32_t height,
    size_t stride, uint32_t channels, const uint8_t *rgba);

struct Notification {
  using Clock = std::chrono::steady_clock;

  uint32_t id = 0;
  std::string summary;
  std::string body;
  std::shared_ptr<const Icon> icon;
  std::vector<Action> actions;
  std::string sender;
  std::string application;
  std::string desktop_entry;
  std::string category;
  SoundHint sound;
  uint8_t urgency = 1;
  uint64_t timestamp = 0;
  int32_t timeout_ms = -1;
  bool unread = true;
  bool shown = false;
  bool transient = false;
  bool action_icons = false;
  bool resident = false;
  std::optional<Placement> placement;
  std::optional<Clock::time_point> deadline;
  std::optional<Clock::duration> remaining;

  void start_timeout();
  plainroot_notification_style_v1 style() const;
};

class Popup {
 public:
  using Callback = void (*)(void *, uint32_t);
  using PauseCallback = void (*)(void *, uint32_t, bool);
  using ActionCallback = void (*)(void *, uint32_t, const char *, plainroot_toolkit_window *);

  Popup(plainroot_toolkit_application *application, const plainroot_toolkit_font_set *fonts,
        uint32_t id, Callback dismiss,
        Callback shown, PauseCallback pause, ActionCallback action, void *data);
  ~Popup();
  Popup(const Popup &) = delete;
  Popup &operator=(const Popup &) = delete;
  uint32_t id() const { return id_; }
  uint64_t output_id() const { return output_id_; }
  uint32_t height() const { return bounds_.height; }
  int32_t gap() const;
  bool prepare(const Notification &notification, uint32_t width, uint32_t height_limit);
  bool show(uint64_t output_id, int32_t left, int32_t top);
  void hide();
  bool release_context();

 private:
  struct Bounds {
    uint32_t width = 0;
    uint32_t height = 0;
    int32_t left = 0;
    int32_t top = 0;
    bool operator==(const Bounds &) const = default;
  };

  struct ActionButton {
    Popup *popup;
    std::string key;
    plainroot_ui_widget *widget = nullptr;
    std::shared_ptr<const Icon> icon;
    bool uploaded = false;
  };

  bool create(uint64_t output_id);
  uint32_t measure_height(bool has_body);
  bool resize();
  bool build_content(const char *language);
  bool set_content(const Notification &notification, bool &has_body);
  bool set_actions(const Notification &notification);
  void update_action_icons();
  static plainroot_ui_result_v1 observe_pointer(
      void *data, plainroot_ui_widget *, const plainroot_ui_event_v1 *event, uint8_t *);
  bool render_body();
  void update_keyboard();
  void update_icon();

  plainroot_toolkit_application *application_;
  const plainroot_toolkit_font_set *fonts_;
  Callback dismiss_;
  Callback shown_;
  PauseCallback pause_;
  ActionCallback action_;
  void *data_;
  plainroot_toolkit_window *window_ = nullptr;
  plainroot_ui_context *context_ = nullptr;
  plainroot_ui_widget *header_ = nullptr;
  plainroot_ui_widget *icon_slot_ = nullptr;
  plainroot_ui_widget *icon_widget_ = nullptr;
  plainroot_ui_widget *symbolic_widget_ = nullptr;
  plainroot_ui_widget *summary_ = nullptr;
  plainroot_ui_widget *application_label_ = nullptr;
  plainroot_ui_widget *timestamp_ = nullptr;
  plainroot_ui_widget *default_action_ = nullptr;
  plainroot_ui_widget *body_ = nullptr;
  plainroot_ui_widget *details_ = nullptr;
  plainroot_ui_widget *actions_ = nullptr;
  plainroot_ui_widget *scroll_ = nullptr;
  Bounds bounds_;
  Bounds requested_bounds_;
  uint32_t height_limit_ = 0;
  const uint32_t id_;
  uint64_t output_id_ = 0;
  std::shared_ptr<const Icon> icon_;
  std::unique_ptr<plainroot_notification_body, decltype(&plainroot_notification_body_destroy)>
      body_model_{nullptr, plainroot_notification_body_destroy};
  std::array<plainroot_render_image_id, PLAINROOT_NOTIFICATION_BODY_IMAGE_LIMIT_V1> body_textures_{};
  std::array<plainroot_render_image_id, maximum_actions> action_textures_{};
  uint32_t body_color_ = PLAINROOT_UI_COLOR_ON_SURFACE_V3;
  plainroot_render_image_id texture_ = 0;
  std::array<plainroot_render_image_id, 3> symbolic_{};
  plainroot_notification_style_v1 style_ = PLAINROOT_NOTIFICATION_STYLE_NORMAL;
  bool icon_dirty_ = false;
  bool ready_ = false;
  bool keyboard_enabled_ = false;
  bool keyboard_armed_ = false;
  bool pointer_present_ = false;
  bool default_action_enabled_ = false;
  bool content_changed_ = false;
  std::vector<ActionButton> action_buttons_;
};

class PopupStack {
 public:
  PopupStack(plainroot_toolkit_application *application, Popup::Callback dismiss,
             Popup::Callback shown, Popup::PauseCallback pause, Popup::ActionCallback action,
             void *data);
  ~PopupStack();
  void refresh(const std::list<Notification> &notifications);

 private:
  plainroot_toolkit_application *application_;
  Popup::Callback dismiss_;
  Popup::Callback shown_;
  Popup::PauseCallback pause_;
  Popup::ActionCallback action_;
  void *data_;
  std::unique_ptr<plainroot_toolkit_font_set, decltype(&plainroot_toolkit_font_set_destroy)>
      fonts_{nullptr, plainroot_toolkit_font_set_destroy};
  std::list<Popup> visible_;
  std::list<Popup> retired_;
  unsigned cleanup_source_ = 0;
};

}  // namespace plainroot::notifications
