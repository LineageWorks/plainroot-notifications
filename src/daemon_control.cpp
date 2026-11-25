#include "daemon_control.hpp"
#include "notifications.hpp"
#include "protocol.h"

#include <glib.h>
#include <systemd/sd-bus.h>

#include <cstdio>
#include <memory>

namespace plainroot::notifications {
namespace {

using Bus = std::unique_ptr<sd_bus, decltype(&sd_bus_unref)>;
using Message = std::unique_ptr<sd_bus_message, decltype(&sd_bus_message_unref)>;

int control_error(const char *message) {
  std::fprintf(stderr, "plainroot-notificationsd: %s\n", message);
  return 1;
}

Bus open_bus() {
  sd_bus *bus = nullptr;
  if (sd_bus_open_user(&bus) >= 0)
    sd_bus_set_method_call_timeout(bus, 2 * G_USEC_PER_SEC);
  return Bus(bus, sd_bus_unref);
}

int get_owner(sd_bus *bus, const char *name, sd_bus_message **reply) {
  sd_bus_error error = SD_BUS_ERROR_NULL;
  const int status = sd_bus_call_method(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
      "org.freedesktop.DBus", "GetNameOwner", &error, reply, "s", name);
  const bool absent = sd_bus_error_has_name(&error, SD_BUS_ERROR_NAME_HAS_NO_OWNER);
  sd_bus_error_free(&error);
  return absent ? 0 : status;
}

void report_not_running() {
  std::puts(tr("plainroot-notificationsd is not running."));
}

}  // namespace

int daemon_status() {
  const auto bus = open_bus();
  if (!bus) return control_error(tr("Could not connect to the session bus."));
  const int result = get_owner(bus.get(), NOTIFICATION_CONTROL_NAME, nullptr);
  if (result < 0) return control_error(tr("Could not determine the notification daemon status."));
  if (result == 0) {
    report_not_running();
    return 3;
  }
  std::puts(tr("plainroot-notificationsd is running."));
  return 0;
}

int stop_daemon() {
  const auto bus = open_bus();
  if (!bus) return control_error(tr("Could not connect to the session bus."));
  sd_bus_message *raw = nullptr;
  const int result = get_owner(bus.get(), NOTIFICATION_CONTROL_NAME, &raw);
  const Message reply(raw, sd_bus_message_unref);
  if (result == 0) {
    report_not_running();
    return 0;
  }
  const char *owner = nullptr;
  if (result < 0 || sd_bus_message_read(reply.get(), "s", &owner) <= 0)
    return control_error(tr("Could not determine the notification daemon status."));

  // A unique name targets this instance even if another starts during shutdown.
  const int requested = sd_bus_call_method(bus.get(), owner, NOTIFICATION_CONTROL_PATH,
      NOTIFICATION_CONTROL_INTERFACE, NOTIFICATION_CONTROL_STOP, nullptr, nullptr, "");
  const auto deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
  do {
    const int remaining = get_owner(bus.get(), owner, nullptr);
    if (remaining == 0) {
      std::puts(tr("plainroot-notificationsd stopped."));
      return 0;
    }
    if (requested < 0 || remaining < 0)
      return control_error(tr("Could not stop the notification daemon."));
    g_usleep(50'000);
  } while (g_get_monotonic_time() < deadline);
  return control_error(tr("The notification daemon did not stop in time."));
}

}  // namespace plainroot::notifications
