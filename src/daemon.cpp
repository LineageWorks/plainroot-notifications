#include "notifications.hpp"
#include "protocol.h"

#include <plainroot/i18n/i18n.h>
#include <plainroot/notifications/client.h>

#include <glib-unix.h>
#include <poll.h>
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

namespace plainroot::notifications {

const char *tr(const char *text) { return plainroot_i18n_gettext_v1(domain, text); }

void Notification::start_timeout() {
  if (shown) return;
  shown = true;
  if (urgency == PLAINROOT_NOTIFICATION_CRITICAL || timeout_ms == 0) return;
  const auto duration = timeout_ms >= 0 ? timeout_ms
      : urgency == PLAINROOT_NOTIFICATION_LOW ? 3500 : 6000;
  deadline = Clock::now() + std::chrono::milliseconds(duration);
}

namespace {

constexpr size_t maximum_active = 64;
constexpr size_t maximum_body_bytes = 16384;

struct BusWatch {
  GSource source;
  sd_bus *bus;
  gpointer tag;
  unsigned events;
  uint64_t deadline;
};

GSourceFuncs watch_functions{
    [](GSource *source, gint *timeout) -> gboolean {
      auto &watch = *reinterpret_cast<BusWatch *>(source);
      *timeout = -1;
      const auto events = sd_bus_get_events(watch.bus);
      if (events < 0 || sd_bus_get_timeout(watch.bus, &watch.deadline) < 0) return TRUE;
      unsigned mask = G_IO_ERR | G_IO_HUP | G_IO_NVAL;
      if ((events & POLLIN) != 0) mask |= G_IO_IN;
      if ((events & POLLOUT) != 0) mask |= G_IO_OUT;
      if ((events & POLLPRI) != 0) mask |= G_IO_PRI;
      // GLib signals its wake descriptor even when given the same mask.
      if (mask != watch.events) {
        g_source_modify_unix_fd(source, watch.tag, static_cast<GIOCondition>(mask));
        watch.events = mask;
      }
      if (watch.deadline == UINT64_MAX) return FALSE;
      const auto now = static_cast<uint64_t>(g_get_monotonic_time());
      if (watch.deadline <= now) return TRUE;
      const auto remaining = watch.deadline - now;
      *timeout = static_cast<gint>(std::min<uint64_t>(
          G_MAXINT, remaining / 1000 + (remaining % 1000 != 0)));
      return FALSE;
    },
    [](GSource *source) -> gboolean {
      const auto &watch = *reinterpret_cast<const BusWatch *>(source);
      return watch.deadline <= static_cast<uint64_t>(g_get_monotonic_time()) ||
          g_source_query_unix_fd(source, watch.tag) != 0;
    },
    [](GSource *, GSourceFunc callback, gpointer data) { return callback(data); },
    nullptr, nullptr, nullptr,
};

int read_urgency(sd_bus_message *message, uint8_t &urgency) {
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
          (status = sd_bus_message_read(message, "y", &urgency)) <= 0 ||
          (status = sd_bus_message_exit_container(message)) < 0)
        return status < 0 ? status : -EBADMSG;
    } else if ((status = sd_bus_message_skip(message, "v")) < 0) {
      return status;
    }
    if ((status = sd_bus_message_exit_container(message)) < 0) return status;
  }
  return status < 0 ? status : sd_bus_message_exit_container(message);
}

class Daemon {
 public:
  explicit Daemon(plainroot_toolkit_application *application)
      : application_(application),
        loop_(application == nullptr ? g_main_loop_new(nullptr, FALSE) : nullptr),
        popup_(application,
            [](void *data, uint32_t id) { static_cast<Daemon *>(data)->close(id, 2); },
            [](void *data, uint32_t id) { static_cast<Daemon *>(data)->shown(id); }, this) {}

  ~Daemon() {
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
    sd_bus_flush_close_unref(bus_);
  }

  int start() {
    auto status = sd_bus_open_user(&bus_);
    if (status < 0) return status;
    status = sd_bus_add_object_vtable(bus_, &slot_, NOTIFICATIONS_PATH,
                                     NOTIFICATIONS_INTERFACE, vtable_, this);
    if (status < 0) return status;
    status = sd_bus_request_name(bus_, NOTIFICATIONS_INTERFACE, 0);
    if (status < 0) return status;
    const int fd = sd_bus_get_fd(bus_);
    if (fd < 0) return fd;
    watch_ = g_source_new(&watch_functions, sizeof(BusWatch));
    auto &watch = *reinterpret_cast<BusWatch *>(watch_);
    watch.bus = bus_;
    watch.events = G_IO_IN;
    watch.deadline = UINT64_MAX;
    watch.tag = g_source_add_unix_fd(watch_, fd, G_IO_IN);
    g_source_set_callback(watch_, [](gpointer data) -> gboolean {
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
    }, this, nullptr);
    g_source_attach(watch_, nullptr);
    const auto quit = [](gpointer data) -> gboolean {
      static_cast<Daemon *>(data)->quit();
      return G_SOURCE_CONTINUE;
    };
    interrupt_ = g_unix_signal_add(SIGINT, quit, this);
    terminate_ = g_unix_signal_add(SIGTERM, quit, this);

    if (application_ != nullptr && plainroot_toolkit_application_set_outputs_changed_callback_v1(
        application_, [](void *data, plainroot_toolkit_application *) {
          auto &daemon = *static_cast<Daemon *>(data);
          daemon.popup_.hide();
          daemon.visible_id_ = 0;
          daemon.refresh_later();
        }, this) != PLAINROOT_TOOLKIT_RESULT_OK)
      return -EIO;
    return 0;
  }

  int run(char *error, size_t capacity) {
    if (loop_ != nullptr) g_main_loop_run(loop_);
    else if (plainroot_toolkit_application_run_v1(application_, error, capacity) !=
             PLAINROOT_TOOLKIT_RESULT_OK)
      return 1;
    return failed_ ? 1 : 0;
  }

 private:
  void quit() {
    if (loop_ != nullptr) g_main_loop_quit(loop_);
    else plainroot_toolkit_application_quit(application_);
  }

  auto find(uint32_t id) {
    return std::ranges::find(notifications_, id, &Notification::id);
  }

  void closed(uint32_t id, uint32_t reason) {
    (void)sd_bus_emit_signal(bus_, NOTIFICATIONS_PATH, NOTIFICATIONS_INTERFACE,
                             "NotificationClosed", "uu", id, reason);
  }

  bool close(uint32_t id, uint32_t reason) {
    const auto entry = find(id);
    if (entry == notifications_.end()) return false;
    notifications_.erase(entry);
    closed(id, reason);
    refresh_later();
    return true;
  }

  void refresh_later() {
    if (refresh_source_ != 0) return;
    refresh_source_ = g_idle_add([](gpointer data) -> gboolean {
      auto &daemon = *static_cast<Daemon *>(data);
      daemon.refresh_source_ = 0;
      daemon.refresh_popup();
      daemon.schedule_expiry();
      return G_SOURCE_REMOVE;
    }, this);
  }

  void refresh_popup() {
    if (application_ == nullptr) return;
    if (notifications_.empty()) {
      popup_.hide();
      visible_id_ = 0;
      return;
    }
    // New messages can appear even when an older message has no timeout.
    const auto &notice = notifications_.front();
    if (visible_id_ == notice.id && notice.shown) return;
    visible_id_ = popup_.show(notice) ? notice.id : 0;
  }

  void shown(uint32_t id) {
    const auto entry = find(id);
    if (entry == notifications_.end()) return;
    entry->start_timeout();
    schedule_expiry();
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
          const auto now = Notification::Clock::now();
          for (auto entry = daemon.notifications_.begin(); entry != daemon.notifications_.end();) {
            if (!entry->deadline || *entry->deadline > now) {
              ++entry;
              continue;
            }
            const auto id = entry->id;
            entry = daemon.notifications_.erase(entry);
            daemon.closed(id, 1);
          }
          daemon.refresh_later();
          return G_SOURCE_REMOVE;
        }, this);
  }

  static int notify(sd_bus_message *message, void *data, sd_bus_error *error) {
    auto &daemon = *static_cast<Daemon *>(data);
    const char *application = nullptr, *icon = nullptr, *summary = nullptr, *body = nullptr;
    uint32_t replaces = 0;
    uint8_t urgency = PLAINROOT_NOTIFICATION_NORMAL;
    int32_t timeout = -1;
    int status = sd_bus_message_read(message, "susss", &application, &replaces, &icon, &summary, &body);
    if (status < 0 || (status = sd_bus_message_skip(message, "as")) < 0 ||
        (status = read_urgency(message, urgency)) < 0 ||
        (status = sd_bus_message_read(message, "i", &timeout)) < 0)
      return status;
    if (timeout < -1 || std::strlen(application) > 1024 ||
        std::strlen(summary) > 4096 || std::strlen(body) > maximum_body_bytes)
      return sd_bus_error_set_const(error, SD_BUS_ERROR_INVALID_ARGS, nullptr);
    if (urgency > PLAINROOT_NOTIFICATION_CRITICAL) urgency = PLAINROOT_NOTIFICATION_NORMAL;

    try {
      const auto entry = daemon.find(replaces);
      const auto is_new = entry == daemon.notifications_.end();
      if (is_new && daemon.notifications_.size() >= maximum_active)
        return sd_bus_error_set_const(error, SD_BUS_ERROR_LIMITS_EXCEEDED, nullptr);
      if (is_new && daemon.next_id_ == std::numeric_limits<uint32_t>::max())
        return sd_bus_error_set_const(error, SD_BUS_ERROR_LIMITS_EXCEEDED, nullptr);
      const auto id = is_new ? ++daemon.next_id_ : replaces;
      Notification notice{id, application, summary, body, urgency, timeout, false, std::nullopt};
      if (daemon.application_ == nullptr) notice.start_timeout();
      if (is_new) daemon.notifications_.push_front(std::move(notice));
      else *entry = std::move(notice);
      daemon.refresh_later();
      return sd_bus_reply_method_return(message, "u", id);
    } catch (const std::bad_alloc &) {
      return -ENOMEM;
    }
  }

  static int close_request(sd_bus_message *message, void *data, sd_bus_error *error) {
    uint32_t id = 0;
    const auto status = sd_bus_message_read(message, "u", &id);
    if (status < 0) return status;
    if (!static_cast<Daemon *>(data)->close(id, 3))
      return sd_bus_error_set_const(error, SD_BUS_ERROR_FAILED, nullptr);
    return sd_bus_reply_method_return(message, "");
  }

  static const sd_bus_vtable vtable_[];
  plainroot_toolkit_application *application_;
  GMainLoop *loop_;
  Popup popup_;
  sd_bus *bus_ = nullptr;
  sd_bus_slot *slot_ = nullptr;
  GSource *watch_ = nullptr;
  std::list<Notification> notifications_;
  guint refresh_source_ = 0, expiry_source_ = 0, interrupt_ = 0, terminate_ = 0;
  uint32_t visible_id_ = 0, next_id_ = 0;
  bool failed_ = false;
};

const sd_bus_vtable Daemon::vtable_[]{
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Notify", NOTIFICATIONS_REQUEST, "u", notify, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("CloseNotification", "u", "", close_request, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetCapabilities", "", "as", [](sd_bus_message *message, void *data, sd_bus_error *) {
      return static_cast<Daemon *>(data)->application_ == nullptr
          ? sd_bus_reply_method_return(message, "as", 0)
          : sd_bus_reply_method_return(message, "as", 1, "body");
    }, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetServerInformation", "", "ssss", [](sd_bus_message *message, void *, sd_bus_error *) {
      return sd_bus_reply_method_return(message, "ssss", "PlainrootDE Notifications",
          "Lineage Works", PLAINROOT_NOTIFICATIONS_VERSION, "1.3");
    }, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("NotificationClosed", "uu", 0),
    SD_BUS_VTABLE_END,
};

}  // namespace
}  // namespace plainroot::notifications

int main(int argc, char **argv) {
  using namespace plainroot::notifications;
  std::array<char, 512> error{};
  plainroot_i18n_options_v1 locale{};
  locale.struct_size = sizeof(locale);
  plainroot_i18n_initialize_v1(&locale, nullptr, 0);
  plainroot_i18n_bind_domain_v1(domain, nullptr, nullptr, 0);
  const bool headless = argc == 2 && std::strcmp(argv[1], "--headless") == 0;
  if (argc > 1 && !headless) {
    std::puts(tr("Usage: plainroot-notificationsd [--headless]"));
    return argc == 2 && std::strcmp(argv[1], "--help") == 0 ? 0 : 2;
  }
  plainroot_toolkit_application_options_v1 options{};
  options.struct_size = sizeof(options);
  options.flags = PLAINROOT_TOOLKIT_APPLICATION_KEEP_ALIVE;
  const auto application = std::unique_ptr<plainroot_toolkit_application,
      decltype(&plainroot_toolkit_application_destroy)>(
      headless ? nullptr : plainroot_toolkit_application_create_v1(&options, error.data(), error.size()),
      plainroot_toolkit_application_destroy);
  if (!headless && !application) {
    std::fprintf(stderr, "%s %s\n", tr("Could not connect to the notification display."), error.data());
    return 1;
  }

  Daemon daemon(application.get());
  const auto status = daemon.start();
  if (status < 0) {
    std::fprintf(stderr, "%s %s\n", tr("Could not start the notification daemon."), std::strerror(-status));
    return 1;
  }
  if (daemon.run(error.data(), error.size()) != 0) {
    std::fprintf(stderr, "%s %s\n", tr("The notification daemon stopped."), error.data());
    return 1;
  }
  return 0;
}
