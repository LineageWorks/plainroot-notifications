#pragma once

#include <plainroot/toolkit/toolkit.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace plainroot::notifications {

inline constexpr const char *domain = "plainroot-notifications";
const char *tr(const char *text);

struct Notification {
  using Clock = std::chrono::steady_clock;

  uint32_t id = 0;
  std::string application;
  std::string summary;
  std::string body;
  uint8_t urgency = 1;
  int32_t timeout_ms = -1;
  bool shown = false;
  std::optional<Clock::time_point> deadline;

  void start_timeout();
};

class Popup {
 public:
  using Callback = void (*)(void *, uint32_t);

  Popup(plainroot_toolkit_application *application, Callback dismiss, Callback shown, void *data);
  ~Popup();
  bool show(const Notification &notification);
  void hide();

 private:
  bool create();
  bool build_content(const char *language);
  bool set_content(const Notification &notification);

  plainroot_toolkit_application *application_;
  Callback dismiss_;
  Callback shown_;
  void *data_;
  plainroot_toolkit_window *window_ = nullptr;
  plainroot_ui_context *context_ = nullptr;
  plainroot_ui_widget *application_label_ = nullptr;
  plainroot_ui_widget *summary_ = nullptr;
  plainroot_ui_widget *body_ = nullptr;
  plainroot_ui_widget *scroll_ = nullptr;
  uint32_t id_ = 0;
  bool ready_ = false;
};

}  // namespace plainroot::notifications
