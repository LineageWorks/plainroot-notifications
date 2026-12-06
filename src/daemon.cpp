#include "notifications.hpp"
#include "bus_watch.h"
#include "daemon_control.hpp"
#include "protocol.h"
#include "retention.hpp"

#include <plainroot/i18n/i18n.h>
#include <plainroot/notifications/client.h>

#include <glib-unix.h>
#include <signal.h>
#include <systemd/sd-bus.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <limits>
#include <list>
#include <memory>
#include <string_view>
#include <tuple>
#include <utility>

namespace plainroot::notifications {

const char *tr(const char *text) { return plainroot_i18n_gettext_v1(domain, text); }

plainroot_notification_style_v1 Notification::style() const {
  if (urgency == PLAINROOT_NOTIFICATION_CRITICAL) return PLAINROOT_NOTIFICATION_STYLE_DANGER;
  if (category == "network.connected" || category == "device.added" ||
      category == "transfer.complete") return PLAINROOT_NOTIFICATION_STYLE_INFO;
  return PLAINROOT_NOTIFICATION_STYLE_NORMAL;
}

void Notification::start_timeout() {
  if (shown) return;
  shown = true;
  if (urgency == PLAINROOT_NOTIFICATION_CRITICAL || timeout_ms == 0) return;
  const auto duration = timeout_ms >= 0 ? timeout_ms
      : style() == PLAINROOT_NOTIFICATION_STYLE_INFO ? 6000
      : urgency == PLAINROOT_NOTIFICATION_LOW ? 3000 : 5000;
  deadline = Clock::now() + std::chrono::milliseconds(duration);
}

namespace {

constexpr size_t maximum_active = 64;
constexpr size_t maximum_body_bytes = 16384;

int read_actions(sd_bus_message *message, std::vector<Action> &actions) {
  int status = sd_bus_message_enter_container(message, 'a', "s");
  if (status <= 0) return status < 0 ? status : -EBADMSG;
  const char *key = nullptr;
  while ((status = sd_bus_message_read(message, "s", &key)) > 0) {
    const char *label = nullptr;
    status = sd_bus_message_read(message, "s", &label);
    if (status < 0) return status;
    if (status == 0) break;
    if (actions.size() == maximum_actions || *key == '\0' || std::strlen(key) > 256 ||
        std::strlen(label) > 256 ||
        (*label == '\0' && std::strcmp(key, "default") != 0))
      continue;
    if (std::ranges::find(actions, key, &Action::key) != actions.end()) continue;
    actions.push_back({key, label});
  }
  return status < 0 ? status : sd_bus_message_exit_container(message);
}

struct RawIcon {
  const uint8_t *pixels = nullptr;
  int32_t width = 0, height = 0, stride = 0, channels = 0;
};

int read_raw_icon(sd_bus_message *message, RawIcon &icon) {
  constexpr auto signature = "iiibiiay";
  int status = sd_bus_message_enter_container(message, 'r', signature);
  if (status <= 0) return status < 0 ? status : -EBADMSG;
  int32_t width, height, stride, bits, channels;
  int alpha;
  status = sd_bus_message_read(message, "iiibii", &width, &height, &stride, &alpha, &bits, &channels);
  if (status <= 0) return status < 0 ? status : -EBADMSG;
  const void *pixels = nullptr;
  size_t size = 0;
  status = sd_bus_message_read_array(message, 'y', &pixels, &size);
  if (status <= 0) return status < 0 ? status : -EBADMSG;
  if (width > 0 && height > 0 && stride > 0 && bits == 8 &&
      channels == (alpha ? 4 : 3) && int64_t(width) * channels <= stride &&
      uint64_t(height - 1) * stride + uint64_t(width) * channels <= size)
    icon = {static_cast<const uint8_t *>(pixels), width, height, stride, channels};
  return sd_bus_message_exit_container(message);
}

struct Hints {
  uint8_t urgency = PLAINROOT_NOTIFICATION_NORMAL;
  bool transient = false;
  bool action_icons = false;
  bool resident = false;
  bool suppress_sound = false;
  const char *image_path = nullptr;
  const char *legacy_image_path = nullptr;
  const char *desktop_entry = "";
  const char *category = "";
  const char *sound_file = "";
  const char *sound_name = "";
  std::optional<int32_t> x, y;
  RawIcon image_data;
  RawIcon legacy_image_data;
  RawIcon legacy_icon_data;
};

int read_hints(sd_bus_message *message, Hints &hints) {
  int status = sd_bus_message_enter_container(message, 'a', "{sv}");
  if (status <= 0) return status < 0 ? status : -EBADMSG;
  while ((status = sd_bus_message_enter_container(message, 'e', "sv")) > 0) {
    const char *key = nullptr;
    const char *contents = nullptr;
    if ((status = sd_bus_message_read(message, "s", &key)) <= 0 ||
        (status = sd_bus_message_peek_type(message, nullptr, &contents)) <= 0)
      return status < 0 ? status : -EBADMSG;
    if (std::strcmp(key, "urgency") == 0 && std::strcmp(contents, "y") == 0) {
      if ((status = sd_bus_message_enter_container(message, 'v', "y")) <= 0 ||
          (status = sd_bus_message_read(message, "y", &hints.urgency)) <= 0 ||
          (status = sd_bus_message_exit_container(message)) < 0)
        return status < 0 ? status : -EBADMSG;
    } else if (std::strcmp(contents, "b") == 0 &&
               (std::strcmp(key, "transient") == 0 || std::strcmp(key, "action-icons") == 0 ||
                std::strcmp(key, "resident") == 0 || std::strcmp(key, "suppress-sound") == 0)) {
      int value = 0;
      if ((status = sd_bus_message_enter_container(message, 'v', "b")) <= 0 ||
          (status = sd_bus_message_read(message, "b", &value)) <= 0 ||
          (status = sd_bus_message_exit_container(message)) < 0)
        return status < 0 ? status : -EBADMSG;
      if (std::strcmp(key, "transient") == 0) hints.transient = value != 0;
      else if (std::strcmp(key, "action-icons") == 0) hints.action_icons = value != 0;
      else if (std::strcmp(key, "resident") == 0) hints.resident = value != 0;
      else hints.suppress_sound = value != 0;
    } else if (std::strcmp(contents, "s") == 0 &&
               (std::strcmp(key, "image-path") == 0 || std::strcmp(key, "image_path") == 0 ||
                std::strcmp(key, "desktop-entry") == 0 || std::strcmp(key, "category") == 0 ||
                std::strcmp(key, "sound-file") == 0 || std::strcmp(key, "sound-name") == 0)) {
      const char *value = nullptr;
      if ((status = sd_bus_message_enter_container(message, 'v', "s")) <= 0 ||
          (status = sd_bus_message_read(message, "s", &value)) <= 0 ||
          (status = sd_bus_message_exit_container(message)) < 0)
        return status < 0 ? status : -EBADMSG;
      if (std::strcmp(key, "desktop-entry") == 0) {
        if (std::strlen(value) <= 256) hints.desktop_entry = value;
      } else if (std::strcmp(key, "category") == 0) {
        if (std::strlen(value) <= 128) hints.category = value;
      } else if (std::strcmp(key, "sound-file") == 0) {
        if (std::strlen(value) <= 4096) hints.sound_file = value;
      } else if (std::strcmp(key, "sound-name") == 0) {
        if (std::strlen(value) <= 256) hints.sound_name = value;
      } else if (std::strcmp(key, "image_path") == 0) {
        hints.legacy_image_path = value;
      } else {
        hints.image_path = value;
      }
    } else if (std::strcmp(contents, "i") == 0 &&
               (std::strcmp(key, "x") == 0 || std::strcmp(key, "y") == 0)) {
      int32_t value = 0;
      if ((status = sd_bus_message_enter_container(message, 'v', "i")) <= 0 ||
          (status = sd_bus_message_read(message, "i", &value)) <= 0 ||
          (status = sd_bus_message_exit_container(message)) < 0)
        return status < 0 ? status : -EBADMSG;
      (key[0] == 'x' ? hints.x : hints.y) = value;
    } else if ((std::strcmp(key, "image-data") == 0 || std::strcmp(key, "image_data") == 0 ||
                std::strcmp(key, "icon_data") == 0) &&
               std::strcmp(contents, "(iiibiiay)") == 0) {
      auto &icon = std::strcmp(key, "icon_data") == 0 ? hints.legacy_icon_data
          : std::strcmp(key, "image_data") == 0 ? hints.legacy_image_data : hints.image_data;
      if ((status = sd_bus_message_enter_container(message, 'v', contents)) <= 0 ||
          (status = read_raw_icon(message, icon)) < 0 ||
          (status = sd_bus_message_exit_container(message)) < 0)
        return status < 0 ? status : -EBADMSG;
    } else if ((status = sd_bus_message_skip(message, "v")) < 0) {
      return status;
    }
    if ((status = sd_bus_message_exit_container(message)) < 0) return status;
  }
  return status < 0 ? status : sd_bus_message_exit_container(message);
}

std::shared_ptr<const Icon> notification_icon(const Hints &hints, const char *app_icon) {
  const auto copy = [](const RawIcon &icon) {
    return copy_icon(icon.width, icon.height, icon.stride, icon.channels, icon.pixels);
  };
  if (hints.image_data.pixels != nullptr) return copy(hints.image_data);
  if (hints.legacy_image_data.pixels != nullptr) return copy(hints.legacy_image_data);
  if (auto image = load_icon(hints.image_path)) return image;
  if (auto image = load_icon(hints.legacy_image_path)) return image;
  if (auto image = load_icon(app_icon)) return image;
  if (hints.legacy_icon_data.pixels != nullptr) return copy(hints.legacy_icon_data);
  return load_desktop_entry_icon(hints.desktop_entry);
}

class Daemon {
 public:
  explicit Daemon(plainroot_toolkit_application *application)
      : application_(application),
        loop_(application == nullptr ? g_main_loop_new(nullptr, FALSE) : nullptr),
        popups_(application,
            [](void *data, uint32_t id) { static_cast<Daemon *>(data)->close(id, 2); },
            [](void *data, uint32_t id) { static_cast<Daemon *>(data)->shown(id); },
            [](void *data, uint32_t id, bool paused) {
              static_cast<Daemon *>(data)->pause_timeout(id, paused);
            },
            [](void *data, uint32_t id, const char *key, plainroot_toolkit_window *window) {
              static_cast<Daemon *>(data)->begin_invocation(id, key, window);
            }, this) {}

  ~Daemon() {
    while (!invocations_.empty()) cancel_invocation(invocations_.front().id);
    for (const auto source : {refresh_source_, expiry_source_, interrupt_, terminate_})
      if (source != 0) g_source_remove(source);
    if (watch_ != nullptr) {
      g_source_destroy(watch_);
      g_source_unref(watch_);
    }
    if (application_ != nullptr)
      plainroot_toolkit_application_set_outputs_changed_callback_v1(application_, nullptr, nullptr);
    if (loop_ != nullptr) g_main_loop_unref(loop_);
    sd_bus_slot_unref(slot_);
    sd_bus_slot_unref(history_slot_);
    sd_bus_slot_unref(control_slot_);
    sd_bus_slot_unref(owner_slot_);
    sd_bus_flush_close_unref(bus_);
  }

  int start() {
    auto status = sd_bus_open_user(&bus_);
    if (status < 0) return status;
    status = sd_bus_add_object_vtable(bus_, &slot_, NOTIFICATIONS_PATH,
                                     NOTIFICATIONS_INTERFACE, vtable_, this);
    if (status < 0) return status;
    status = sd_bus_add_object_vtable(bus_, &history_slot_, NOTIFICATIONS_PATH,
                                     NOTIFICATION_HISTORY_INTERFACE, history_vtable_, this);
    if (status < 0) return status;
    status = sd_bus_add_object_vtable(bus_, &control_slot_, NOTIFICATION_CONTROL_PATH,
                                     NOTIFICATION_CONTROL_INTERFACE, control_vtable_, this);
    if (status < 0) return status;
    status = sd_bus_request_name(bus_, NOTIFICATIONS_INTERFACE, 0);
    if (status < 0) return status;
    status = sd_bus_add_match(bus_, &owner_slot_,
        "type='signal',sender='org.freedesktop.DBus',path='/org/freedesktop/DBus',"
        "interface='org.freedesktop.DBus',member='NameOwnerChanged',arg2=''",
        [](sd_bus_message *message, void *data, sd_bus_error *) {
          const char *name = nullptr;
          if (sd_bus_message_read(message, "s", &name) <= 0 || name[0] != ':') return 0;
          auto &daemon = *static_cast<Daemon *>(data);
          const auto belongs_to_owner = [&](const auto &entry) {
            return entry.sender == name && !entry.actions.empty();
          };
          if (std::ranges::any_of(daemon.history_, belongs_to_owner) ||
              std::ranges::any_of(daemon.notifications_, belongs_to_owner))
            daemon.publish_history();
          return 0;
        }, this);
    if (status < 0) return status;
    sd_id128_t bus_id{};
    std::array<char, SD_ID128_STRING_MAX> bus_id_text{};
    if (sd_bus_get_bus_id(bus_, &bus_id) >= 0) sd_id128_to_string(bus_id, bus_id_text.data());
    try {
      if (!store_.open(bus_id_text.data()) || !store_.read(next_id_, history_)) {
        store_.close();
        g_warning("Unable to open persistent notification history");
      }
    } catch (const std::bad_alloc &) {
      return -ENOMEM;
    }
    if (application_ != nullptr) sound_.initialize();
    watch_ = notification_bus_watch_attach(bus_, [](gpointer data) -> gboolean {
      auto &daemon = *static_cast<Daemon *>(data);
      for (unsigned i = 0; i < 32; ++i) {
        const auto status = sd_bus_process(daemon.bus_, nullptr);
        if (status == 0) break;
        if (status == -EINTR) continue;
        if (status < 0) {
          daemon.failed_ = status != -ECONNRESET && status != -ENOTCONN && status != -EPIPE;
          daemon.quit();
          return G_SOURCE_REMOVE;
        }
      }
      return G_SOURCE_CONTINUE;
    }, this);
    if (watch_ == nullptr) return -EIO;
    const auto quit = [](gpointer data) -> gboolean {
      static_cast<Daemon *>(data)->quit();
      return G_SOURCE_CONTINUE;
    };
    interrupt_ = g_unix_signal_add(SIGINT, quit, this);
    terminate_ = g_unix_signal_add(SIGTERM, quit, this);

    if (application_ != nullptr && plainroot_toolkit_application_set_outputs_changed_callback_v1(
        application_, [](void *data, plainroot_toolkit_application *) {
          static_cast<Daemon *>(data)->refresh_later();
        }, this) != PLAINROOT_TOOLKIT_RESULT_OK)
      return -EIO;
    status = sd_bus_request_name(bus_, NOTIFICATION_CONTROL_NAME, 0);
    return status < 0 ? status : 0;
  }

  int run(char *error, size_t capacity) {
    if (loop_ != nullptr) g_main_loop_run(loop_);
    else if (plainroot_toolkit_application_run_v1(application_, error, capacity) !=
             PLAINROOT_TOOLKIT_RESULT_OK)
      return 1;
    return failed_ ? 1 : 0;
  }

 private:
  struct Invocation {
    Daemon *daemon;
    uint32_t id;
    std::string key;
    uint64_t request = 0;
    guint timeout = 0;
  };

  void quit() {
    if (loop_ != nullptr) g_main_loop_quit(loop_);
    else plainroot_toolkit_application_quit(application_);
  }

  auto find(uint32_t id) {
    return std::ranges::find(notifications_, id, &Notification::id);
  }

  auto find_history(uint32_t id) {
    return std::ranges::find(history_, id, &Notification::id);
  }

  void closed(uint32_t id, uint32_t reason) {
    (void)sd_bus_emit_signal(bus_, NOTIFICATIONS_PATH, NOTIFICATIONS_INTERFACE,
                             "NotificationClosed", "uu", id, reason);
  }

  void erase_active(std::list<Notification>::iterator entry) {
    cancel_invocation(entry->id);
    sound_.cancel(entry->id);
    notifications_.erase(entry);
    refresh_later();
  }

  bool close(uint32_t id, uint32_t reason) {
    const auto entry = find(id);
    if (entry != notifications_.end()) {
      if (!remove_persisted(*entry)) return false;
      erase_active(entry);
    } else {
      const auto missed = find_history(id);
      if (missed == history_.end() || !store_.available() || !remove_persisted(*missed))
        return false;
      if (!missed->sender.empty()) closed(id, reason);
      history_.erase(missed);
      publish_history();
      return true;
    }
    closed(id, reason);
    publish_history();
    return true;
  }

  bool remove_persisted(const Notification &notice) {
    if (!store_.available() || notice.transient || store_.remove(notice.id)) return true;
    g_warning("Unable to remove a notification from persistent history");
    return false;
  }

  void refresh_later() {
    if (refresh_source_ != 0) return;
    refresh_source_ = g_idle_add([](gpointer data) -> gboolean {
      auto &daemon = *static_cast<Daemon *>(data);
      daemon.refresh_source_ = 0;
      if (daemon.application_ != nullptr) daemon.popups_.refresh(daemon.notifications_);
      daemon.schedule_expiry();
      return G_SOURCE_REMOVE;
    }, this);
  }

  void shown(uint32_t id) {
    const auto entry = find(id);
    if (entry == notifications_.end() || entry->shown) return;
    sound_.play(id, entry->sound);
    entry->start_timeout();
    schedule_expiry();
  }

  void pause_timeout(uint32_t id, bool paused) {
    const auto entry = find(id);
    if (entry == notifications_.end()) return;
    const auto now = Notification::Clock::now();
    if (paused && entry->deadline) {
      entry->remaining = std::max(Notification::Clock::duration::zero(), *entry->deadline - now);
      entry->deadline.reset();
    } else if (!paused && entry->remaining) {
      entry->deadline = now + *entry->remaining;
      entry->remaining.reset();
    } else {
      return;
    }
    schedule_expiry();
  }

  void cancel_invocation(uint32_t id) {
    const auto pending = std::ranges::find(invocations_, id, &Invocation::id);
    if (pending == invocations_.end()) return;
    if (pending->timeout != 0) g_source_remove(pending->timeout);
    if (pending->request != 0)
      plainroot_toolkit_application_cancel_activation_token_v1(application_, pending->request);
    invocations_.erase(pending);
  }

  void finish_invocation(Invocation &pending, const char *token) {
    const auto id = pending.id;
    const auto key = std::move(pending.key);
    cancel_invocation(id);
    invoke(id, key.c_str(), token);
  }

  void begin_invocation(uint32_t id, const char *key, plainroot_toolkit_window *window) {
    const auto entry = find(id);
    if (entry == notifications_.end() ||
        std::ranges::find(entry->actions, key, &Action::key) == entry->actions.end() ||
        std::ranges::find(invocations_, id, &Invocation::id) != invocations_.end())
      return;
    entry->deadline.reset();
    entry->remaining.reset();
    schedule_expiry();
    try {
      auto &pending = invocations_.emplace_back(Invocation{this, id, key});
      pending.request = plainroot_toolkit_window_request_activation_token_v1(window,
          [](void *data, const char *token) {
            auto &pending = *static_cast<Invocation *>(data);
            pending.request = 0;
            pending.daemon->finish_invocation(pending, token);
          }, &pending);
      if (pending.request == 0) {
        finish_invocation(pending, nullptr);
        return;
      }
      pending.timeout = g_timeout_add(250, [](gpointer data) -> gboolean {
        auto &pending = *static_cast<Invocation *>(data);
        pending.timeout = 0;
        pending.daemon->finish_invocation(pending, nullptr);
        return G_SOURCE_REMOVE;
      }, &pending);
    } catch (const std::bad_alloc &) {
      invoke(id, key, nullptr);
    }
  }

  void action_signal(const Notification &entry, const char *member, const char *value) {
    sd_bus_message *raw = nullptr;
    const int result = sd_bus_message_new_signal(bus_, &raw, NOTIFICATIONS_PATH,
                                                NOTIFICATIONS_INTERFACE, member);
    const std::unique_ptr<sd_bus_message, decltype(&sd_bus_message_unref)>
        signal(raw, sd_bus_message_unref);
    if (result >= 0 && sd_bus_message_set_destination(signal.get(), entry.sender.c_str()) >= 0 &&
        sd_bus_message_append(signal.get(), "us", entry.id, value) >= 0)
      (void)sd_bus_send(bus_, signal.get(), nullptr);
  }

  bool invoke(uint32_t id, const char *key, const char *token, bool from_history = false) {
    const auto active = find(id);
    const bool retained = from_history && active == notifications_.end();
    const auto entry = retained ? find_history(id) : active;
    if (entry == (retained ? history_.end() : notifications_.end()) ||
        entry->sender.empty() ||
        std::ranges::find(entry->actions, key, &Action::key) == entry->actions.end() ||
        (from_history && entry->transient))
      return false;
    const bool stays_open = entry->resident && !entry->transient;
    if (!stays_open && !remove_persisted(*entry)) return false;
    if (token != nullptr && *token != '\0') action_signal(*entry, "ActivationToken", token);
    action_signal(*entry, "ActionInvoked", key);
    if (stays_open) {
      entry->deadline.reset();
      entry->remaining.reset();
      schedule_expiry();
    } else if (retained) {
      history_.erase(entry);
      closed(id, 2);
      publish_history();
    } else {
      erase_active(entry);
      closed(id, 2);
      publish_history();
    }
    return true;
  }

  void publish_history() {
    (void)sd_bus_emit_properties_changed(bus_, NOTIFICATIONS_PATH,
        NOTIFICATION_HISTORY_INTERFACE, NOTIFICATION_HISTORY_PROPERTY,
        NOTIFICATION_HISTORY_PROPERTY_V2, NOTIFICATION_HISTORY_PROPERTY_V3,
        NOTIFICATION_HISTORY_PROPERTY_V4, NOTIFICATION_HISTORY_PROPERTY_V5,
        NOTIFICATION_HISTORY_PROPERTY_V6, nullptr);
  }

  static int dismiss_history_entry(sd_bus_message *message, void *data, sd_bus_error *error) {
    auto &daemon = *static_cast<Daemon *>(data);
    uint32_t id = 0;
    const int status = sd_bus_message_read(message, "u", &id);
    if (status < 0) return status;
    const auto active = daemon.find(id);
    if (active != daemon.notifications_.end() && !active->transient) {
      if (!daemon.close(id, 2)) return sd_bus_error_set_const(error, SD_BUS_ERROR_FAILED, nullptr);
      return sd_bus_reply_method_return(message, "");
    }
    const auto entry = daemon.find_history(id);
    if (entry == daemon.history_.end()) return sd_bus_reply_method_return(message, "");
    if (daemon.store_.available()) {
      if (!daemon.close(id, 2)) return sd_bus_error_set_const(error, SD_BUS_ERROR_FAILED, nullptr);
    } else {
      daemon.history_.erase(entry);
      daemon.publish_history();
    }
    return sd_bus_reply_method_return(message, "");
  }

  static int mark_read(sd_bus_message *message, void *data, sd_bus_error *error) {
    auto &daemon = *static_cast<Daemon *>(data);
    if (daemon.store_.available() && !daemon.store_.mark_read())
      return sd_bus_error_set_const(error, SD_BUS_ERROR_FAILED, nullptr);
    bool changed = false;
    for (auto *list : {&daemon.notifications_, &daemon.history_})
      for (auto &entry : *list)
        if (!entry.transient) changed |= std::exchange(entry.unread, false);
    if (changed) daemon.publish_history();
    return sd_bus_reply_method_return(message, "");
  }

  static int clear_history(sd_bus_message *message, void *data, sd_bus_error *error) {
    auto &daemon = *static_cast<Daemon *>(data);
    // The current urgency is authoritative, including any replacement that
    // arrived after the panel last fetched a snapshot.
    bool success = true;
    bool changed = false;
    for (auto *list : {&daemon.notifications_, &daemon.history_}) {
      for (auto entry = list->begin(); entry != list->end();) {
        const auto current = entry++;
        if (current->transient || current->urgency == PLAINROOT_NOTIFICATION_CRITICAL) continue;
        if (!daemon.remove_persisted(*current)) {
          success = false;
          continue;
        }
        if (list == &daemon.notifications_) {
          daemon.closed(current->id, 2);
          daemon.erase_active(current);
        } else {
          if (!current->sender.empty()) daemon.closed(current->id, 2);
          list->erase(current);
        }
        changed = true;
      }
    }
    if (changed) daemon.publish_history();
    return success ? sd_bus_reply_method_return(message, "")
                   : sd_bus_error_set_const(error, SD_BUS_ERROR_FAILED, nullptr);
  }

  static int get_history(sd_bus *, const char *, const char *, const char *property,
                         sd_bus_message *reply, void *data, sd_bus_error *) {
    const auto &daemon = *static_cast<Daemon *>(data);
    const bool include_live = std::strcmp(property, NOTIFICATION_HISTORY_PROPERTY_V6) == 0;
    const bool include_actions = include_live ||
        std::strcmp(property, NOTIFICATION_HISTORY_PROPERTY_V5) == 0;
    const bool include_sender = include_actions ||
        std::strcmp(property, NOTIFICATION_HISTORY_PROPERTY_V4) == 0;
    const bool include_icon = include_sender ||
        std::strcmp(property, NOTIFICATION_HISTORY_PROPERTY_V3) == 0;
    const bool include_urgency = std::strcmp(property, NOTIFICATION_HISTORY_PROPERTY_V2) == 0;
    const auto *signature = include_live ? NOTIFICATION_HISTORY_ITEM_V6
        : include_actions ? NOTIFICATION_HISTORY_ITEM_V5
        : include_sender ? NOTIFICATION_HISTORY_ITEM_V4
        : include_icon ? NOTIFICATION_HISTORY_ITEM_V3
        : include_urgency ? NOTIFICATION_HISTORY_ITEM_V2 : NOTIFICATION_HISTORY_ITEM;
    int status = sd_bus_message_open_container(reply, 'a', signature);
    if (status < 0) return status;
    const auto append = [&](const Notification &entry) -> int {
      if (include_icon) {
        const auto &icon = entry.icon;
        if ((status = sd_bus_message_open_container(reply, 'r', include_live
                ? NOTIFICATION_HISTORY_FIELDS_V6 : include_actions
                ? NOTIFICATION_HISTORY_FIELDS_V5 : include_sender
                ? NOTIFICATION_HISTORY_FIELDS_V4 : NOTIFICATION_HISTORY_FIELDS_V3)) < 0 ||
            (status = sd_bus_message_append(reply, "ussyuu", entry.id, entry.summary.c_str(),
                entry.body.c_str(), static_cast<int>(entry.urgency),
                icon ? icon->width : 0U, icon ? icon->height : 0U)) < 0 ||
            (status = sd_bus_message_append_array(reply, 'y',
                icon ? icon->rgba.data() : nullptr, icon ? icon->rgba.size() : 0)) < 0)
          return status;
        if (include_sender && (status = sd_bus_message_append(reply, "sss",
                entry.application.c_str(), entry.desktop_entry.c_str(), entry.category.c_str())) < 0)
          return status;
        if (include_actions && (status = daemon.append_history_actions(reply, entry)) < 0)
          return status;
        if (include_live && (status = sd_bus_message_append(reply, "tyb", entry.timestamp,
                static_cast<int>(entry.style()), int(entry.unread))) < 0)
          return status;
        status = sd_bus_message_close_container(reply);
      } else if (include_urgency) {
        status = sd_bus_message_append(reply, signature, entry.id, entry.summary.c_str(),
                                       entry.body.c_str(), static_cast<int>(entry.urgency));
      } else {
        status = sd_bus_message_append(reply, signature, entry.id, entry.summary.c_str(),
                                       entry.body.c_str());
      }
      return status;
    };
    if (include_live) {
      std::array<const Notification *, maximum_active + PLAINROOT_NOTIFICATION_HISTORY_LIMIT_V1> entries{};
      size_t count = 0;
      for (const auto *list : {&daemon.notifications_, &daemon.history_})
        for (const auto &entry : *list)
          if (!entry.transient) entries[count++] = &entry;
      std::sort(entries.begin(), entries.begin() + count, [](const auto *left, const auto *right) {
        return std::tie(left->timestamp, left->id) > std::tie(right->timestamp, right->id);
      });
      count = std::min<size_t>(count, PLAINROOT_NOTIFICATION_HISTORY_LIMIT_V1);
      for (size_t i = 0; i < count; ++i)
        if ((status = append(*entries[i])) < 0) return status;
    } else {
      for (const auto &entry : daemon.history_)
        if ((status = append(entry)) < 0) return status;
    }
    return sd_bus_message_close_container(reply);
  }

  int append_history_actions(sd_bus_message *reply, const Notification &entry) const {
    const int icon_hint = entry.action_icons;
    int status = sd_bus_message_append(reply, "b", icon_hint);
    if (status < 0 || (status = sd_bus_message_open_container(reply, 'a', "(ss)")) < 0)
      return status;
    if (!entry.actions.empty() && !entry.sender.empty()) {
      sd_bus_creds *owner = nullptr;
      const int current = sd_bus_get_name_creds(bus_, entry.sender.c_str(),
                                               SD_BUS_CREDS_PID, &owner);
      sd_bus_creds_unref(owner);
      if (current >= 0) {
        for (const auto &action : entry.actions)
          if ((status = sd_bus_message_append(reply, "(ss)", action.key.c_str(),
                                              action.label.c_str())) < 0)
            return status;
      }
    }
    return sd_bus_message_close_container(reply);
  }

  static int invoke_history_entry(sd_bus_message *message, void *data, sd_bus_error *error) {
    auto &daemon = *static_cast<Daemon *>(data);
    uint32_t id = 0;
    const char *key = nullptr, *token = nullptr;
    const int status = sd_bus_message_read(message, "uss", &id, &key, &token);
    if (status < 0) return status;
    if (id == 0 || *key == '\0' || std::strlen(key) > 256 || std::strlen(token) > 4096)
      return sd_bus_error_set_const(error, SD_BUS_ERROR_INVALID_ARGS, nullptr);
    if (!daemon.invoke(id, key, token, true))
      return sd_bus_error_set_const(error, SD_BUS_ERROR_FAILED, nullptr);
    return sd_bus_reply_method_return(message, "");
  }

  void expire_due() {
    const auto now = Notification::Clock::now();
    auto history_position = history_.begin();
    bool history_changed = false;
    for (auto entry = notifications_.begin(); entry != notifications_.end();) {
      const auto current = entry++;
      if (!current->deadline || *current->deadline > now) continue;
      const auto id = current->id;
      const bool closes = current->transient || current->timeout_ms >= 0 || !store_.available();
      if (current->transient) {
        notifications_.erase(current);
      } else {
        if (closes) {
          // Keep a display snapshot after an actual protocol expiration.
          const auto sender = std::exchange(current->sender, {});
          const auto actions = std::exchange(current->actions, {});
          if (store_.available() && !store_.write(next_id_, *current)) {
            current->sender = sender;
            current->actions = actions;
            current->deadline = now + std::chrono::seconds(2);
            continue;
          }
        }
        current->deadline.reset();
        history_.splice(history_position, notifications_, current);
        history_changed = true;
      }
      if (closes) closed(id, 1);
      sound_.cancel(id);
    }
    if (history_changed) {
      while (history_.size() > PLAINROOT_NOTIFICATION_HISTORY_LIMIT_V1)
        history_.pop_back();
      publish_history();
    }
  }

  void schedule_expiry() {
    if (expiry_source_ != 0) g_source_remove(expiry_source_);
    expiry_source_ = 0;
    std::optional<Notification::Clock::time_point> earliest;
    for (const auto &notice : notifications_)
      if (notice.deadline && (!earliest || *notice.deadline < *earliest))
        earliest = notice.deadline;
    if (!earliest) return;
    const auto delay = std::chrono::ceil<std::chrono::milliseconds>(
        *earliest - Notification::Clock::now());
    expiry_source_ = g_timeout_add(static_cast<guint>(std::max<int64_t>(1, delay.count())),
        [](gpointer data) -> gboolean {
          auto &daemon = *static_cast<Daemon *>(data);
          daemon.expiry_source_ = 0;
          daemon.expire_due();
          daemon.refresh_later();
          return G_SOURCE_REMOVE;
        }, this);
  }

  static int notify(sd_bus_message *message, void *data, sd_bus_error *error) {
    auto &daemon = *static_cast<Daemon *>(data);
    const char *application = nullptr, *icon = nullptr, *summary = nullptr, *body = nullptr;
    uint32_t replaces = 0;
    Hints hints;
    int32_t timeout = -1;
    try {
      std::vector<Action> actions;
      int status = sd_bus_message_read(message, "susss", &application, &replaces, &icon, &summary, &body);
      if (status < 0 || (status = read_actions(message, actions)) < 0 ||
          (status = read_hints(message, hints)) < 0 ||
          (status = sd_bus_message_read(message, "i", &timeout)) < 0)
        return status;
      if (timeout < -1 || std::strlen(application) > 1024 ||
          std::strlen(summary) > 4096 || std::strlen(body) > maximum_body_bytes)
        return sd_bus_error_set_const(error, SD_BUS_ERROR_INVALID_ARGS, nullptr);
      if (hints.urgency > PLAINROOT_NOTIFICATION_CRITICAL)
        hints.urgency = PLAINROOT_NOTIFICATION_NORMAL;
      const auto active = daemon.find(replaces);
      const auto missed = active == daemon.notifications_.end() && daemon.store_.available()
          ? daemon.find_history(replaces) : daemon.history_.end();
      const bool from_history = missed != daemon.history_.end() && !missed->sender.empty();
      const bool is_new = active == daemon.notifications_.end() && !from_history;
      if (is_new && replaces != 0)
        return sd_bus_error_set_const(error, SD_BUS_ERROR_FAILED, nullptr);
      if ((is_new || from_history) && daemon.notifications_.size() >= maximum_active)
        return sd_bus_error_set_const(error, SD_BUS_ERROR_LIMITS_EXCEEDED, nullptr);
      if (daemon.store_.available() && !hints.transient && !from_history &&
          (is_new || active->transient) &&
          daemon.history_.size() + std::ranges::count_if(daemon.notifications_, [](const auto &notice) {
            return !notice.transient;
          }) >= PLAINROOT_NOTIFICATION_HISTORY_LIMIT_V1)
        return sd_bus_error_set_const(error, SD_BUS_ERROR_LIMITS_EXCEEDED, nullptr);
      if (is_new && daemon.next_id_ == std::numeric_limits<uint32_t>::max())
        return sd_bus_error_set_const(error, SD_BUS_ERROR_LIMITS_EXCEEDED, nullptr);
      const auto id = is_new ? daemon.next_id_ + 1 : replaces;
      Notification notice{.id = id, .summary = summary, .body = body,
                          .icon = notification_icon(hints, icon),
                          .actions = std::move(actions), .sender = sd_bus_message_get_sender(message),
                          .application = application, .desktop_entry = hints.desktop_entry,
                          .category = hints.category,
                          .sound = {hints.sound_file, hints.sound_name, hints.suppress_sound},
                          .urgency = hints.urgency,
                          .timestamp = static_cast<uint64_t>(g_get_real_time() / G_USEC_PER_SEC),
                          .timeout_ms = timeout,
                          .transient = hints.transient, .action_icons = hints.action_icons,
                          .resident = hints.resident, .placement = std::nullopt,
                          .deadline = std::nullopt, .remaining = std::nullopt};
      if (hints.x && hints.y) notice.placement = Placement{*hints.x, *hints.y};
      if (daemon.application_ == nullptr) notice.start_timeout();
      const auto sequence = is_new ? id : daemon.next_id_;
      if (is_new) {
        daemon.notifications_.push_front(std::move(notice));
        if (daemon.store_.available() && !daemon.store_.write(sequence, daemon.notifications_.front())) {
          daemon.notifications_.pop_front();
          return sd_bus_error_set_const(error, SD_BUS_ERROR_FAILED, nullptr);
        }
        daemon.next_id_ = sequence;
      } else {
        if (daemon.store_.available() && !daemon.store_.write(sequence, notice))
          return sd_bus_error_set_const(error, SD_BUS_ERROR_FAILED, nullptr);
        daemon.cancel_invocation(id);
        daemon.sound_.cancel(id);
        if (from_history) {
          *missed = std::move(notice);
          daemon.notifications_.splice(daemon.notifications_.begin(), daemon.history_, missed);
        } else {
          *active = std::move(notice);
        }
      }
      daemon.refresh_later();
      daemon.publish_history();
      return sd_bus_reply_method_return(message, "u", id);
    } catch (const std::bad_alloc &) {
      return -ENOMEM;
    }
  }

  static int close_request(sd_bus_message *message, void *data, sd_bus_error *error) {
    uint32_t id = 0;
    const auto status = sd_bus_message_read(message, "u", &id);
    if (status < 0) return status;
    auto &daemon = *static_cast<Daemon *>(data);
    const auto retained = daemon.find_history(id);
    if ((retained != daemon.history_.end() && retained->sender.empty()) || !daemon.close(id, 3))
      return sd_bus_error_set_const(error, SD_BUS_ERROR_FAILED, nullptr);
    return sd_bus_reply_method_return(message, "");
  }

  static int capabilities(sd_bus_message *message, void *data, sd_bus_error *) {
    const auto &daemon = *static_cast<Daemon *>(data);
    if (daemon.application_ == nullptr) return sd_bus_reply_method_return(message, "as", 0);
    const std::array capabilities{"body", "icon-static", "body-markup", "body-hyperlinks",
        "body-images", "actions", "action-icons",
        daemon.store_.available() ? "persistence" : nullptr,
        daemon.sound_.available() ? "sound" : nullptr};
    sd_bus_message *raw = nullptr;
    int status = sd_bus_message_new_method_return(message, &raw);
    const std::unique_ptr<sd_bus_message, decltype(&sd_bus_message_unref)>
        reply(raw, sd_bus_message_unref);
    if (status < 0 || (status = sd_bus_message_open_container(reply.get(), 'a', "s")) < 0)
      return status;
    for (const auto *capability : capabilities)
      if (capability != nullptr &&
          (status = sd_bus_message_append_basic(reply.get(), 's', capability)) < 0)
        return status;
    status = sd_bus_message_close_container(reply.get());
    return status < 0 ? status : sd_bus_send(daemon.bus_, reply.get(), nullptr);
  }

  static const sd_bus_vtable vtable_[];
  static const sd_bus_vtable history_vtable_[];
  static const sd_bus_vtable control_vtable_[];
  plainroot_toolkit_application *application_;
  GMainLoop *loop_;
  PopupStack popups_;
  sd_bus *bus_ = nullptr;
  sd_bus_slot *slot_ = nullptr;
  sd_bus_slot *history_slot_ = nullptr;
  sd_bus_slot *control_slot_ = nullptr;
  sd_bus_slot *owner_slot_ = nullptr;
  GSource *watch_ = nullptr;
  std::list<Notification> notifications_;
  std::list<Notification> history_;
  std::list<Invocation> invocations_;
  NotificationStore store_;
  NotificationSound sound_;
  guint refresh_source_ = 0, expiry_source_ = 0, interrupt_ = 0, terminate_ = 0;
  uint32_t next_id_ = 0;
  bool failed_ = false;
};

const sd_bus_vtable Daemon::vtable_[]{
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Notify", NOTIFICATIONS_REQUEST, "u", notify, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("CloseNotification", "u", "", close_request, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetCapabilities", "", "as", capabilities, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetServerInformation", "", "ssss", [](sd_bus_message *message, void *, sd_bus_error *) {
      return sd_bus_reply_method_return(message, "ssss", "PlainrootDE Notifications",
          "Lineage Works", PLAINROOT_NOTIFICATIONS_VERSION, "1.3");
    }, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("NotificationClosed", "uu", 0),
    SD_BUS_SIGNAL("ActionInvoked", "us", 0),
    SD_BUS_SIGNAL("ActivationToken", "us", 0),
    SD_BUS_VTABLE_END,
};

const sd_bus_vtable Daemon::history_vtable_[]{
    SD_BUS_VTABLE_START(0),
    SD_BUS_PROPERTY(NOTIFICATION_HISTORY_PROPERTY, NOTIFICATION_HISTORY_SIGNATURE,
        get_history, 0, SD_BUS_VTABLE_PROPERTY_EMITS_INVALIDATION),
    SD_BUS_PROPERTY(NOTIFICATION_HISTORY_PROPERTY_V2, NOTIFICATION_HISTORY_SIGNATURE_V2,
        get_history, 0, SD_BUS_VTABLE_PROPERTY_EMITS_INVALIDATION),
    SD_BUS_PROPERTY(NOTIFICATION_HISTORY_PROPERTY_V3, NOTIFICATION_HISTORY_SIGNATURE_V3,
        get_history, 0, SD_BUS_VTABLE_PROPERTY_EMITS_INVALIDATION),
    SD_BUS_PROPERTY(NOTIFICATION_HISTORY_PROPERTY_V4, NOTIFICATION_HISTORY_SIGNATURE_V4,
        get_history, 0, SD_BUS_VTABLE_PROPERTY_EMITS_INVALIDATION),
    SD_BUS_PROPERTY(NOTIFICATION_HISTORY_PROPERTY_V5, NOTIFICATION_HISTORY_SIGNATURE_V5,
        get_history, 0, SD_BUS_VTABLE_PROPERTY_EMITS_INVALIDATION),
    SD_BUS_PROPERTY(NOTIFICATION_HISTORY_PROPERTY_V6, NOTIFICATION_HISTORY_SIGNATURE_V6,
        get_history, 0, SD_BUS_VTABLE_PROPERTY_EMITS_INVALIDATION),
    SD_BUS_METHOD(NOTIFICATION_HISTORY_DISMISS, "u", "", dismiss_history_entry,
        SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD(NOTIFICATION_HISTORY_INVOKE, "uss", "", invoke_history_entry,
        SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD(NOTIFICATION_HISTORY_READ, "", "", mark_read, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD(NOTIFICATION_HISTORY_CLEAR, "", "", clear_history, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END,
};

const sd_bus_vtable Daemon::control_vtable_[]{
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD(NOTIFICATION_CONTROL_STOP, "", "", [](sd_bus_message *message, void *data,
                                                        sd_bus_error *) {
      const int result = sd_bus_reply_method_return(message, "");
      if (result >= 0) static_cast<Daemon *>(data)->quit();
      return result;
    }, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END,
};

int run_daemon(bool no_display, int ready_fd = -1) {
  std::array<char, 512> error{};
  plainroot_toolkit_application_options_v1 options{};
  options.struct_size = sizeof(options);
  options.flags = PLAINROOT_TOOLKIT_APPLICATION_KEEP_ALIVE;
  const auto application = std::unique_ptr<plainroot_toolkit_application,
      decltype(&plainroot_toolkit_application_destroy)>(
      no_display ? nullptr : plainroot_toolkit_application_create_v1(&options, error.data(), error.size()),
      plainroot_toolkit_application_destroy);
  if (!no_display && !application) {
    std::fprintf(stderr, "%s %s\n", tr("Could not connect to the notification display."), error.data());
    return 1;
  }

  Daemon daemon(application.get());
  const auto status = daemon.start();
  if (status < 0) {
    std::fprintf(stderr, "%s %s\n", tr("Could not start the notification daemon."), std::strerror(-status));
    return 1;
  }
  if (!announce_daemon_ready(ready_fd)) return 1;
  if (daemon.run(error.data(), error.size()) != 0) {
    std::fprintf(stderr, "%s %s\n", tr("The notification daemon stopped."), error.data());
    return 1;
  }
  return 0;
}

}  // namespace
}  // namespace plainroot::notifications

int main(int argc, char **argv) {
  using namespace plainroot::notifications;
  plainroot_i18n_options_v1 locale{};
  locale.struct_size = sizeof(locale);
  plainroot_i18n_initialize_v1(&locale, nullptr, 0);
  plainroot_i18n_bind_domain_v1(domain, nullptr, nullptr, 0);
  const auto command = argc > 1 ? std::string_view(argv[1]) : std::string_view("--run");
  if (argc == 2 && command == "--status") return daemon_status();
  if (argc == 2 && command == "--stop") return stop_daemon();
  const auto option = argc == 3 && command == "--run" ? std::string_view(argv[2])
      : argc == 2 && command == "--headless" ? command : std::string_view{};
  if (option == "--headless") return run_detached([](int fd) { return run_daemon(false, fd); });
  if (option == "--no-display") return run_daemon(true);
  if (argc <= 2 && command == "--run") return run_daemon(false);
  const bool help = argc == 2 && command == "--help";
  std::fprintf(help ? stdout : stderr, "%s\n",
      tr("Usage: plainroot-notificationsd --run [--headless | --no-display]\n"
         "       plainroot-notificationsd --status | --stop"));
  return help ? 0 : 2;
}
