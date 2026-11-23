#include <plainroot/notifications/client.h>

#include "protocol.h"

#include <errno.h>
#include <systemd/sd-bus.h>

static plainroot_notifications_result_v1 result(int status, const sd_bus_error *error) {
  if (status >= 0) return PLAINROOT_NOTIFICATIONS_OK;
  if (sd_bus_error_has_name(error, SD_BUS_ERROR_SERVICE_UNKNOWN) ||
      sd_bus_error_has_name(error, SD_BUS_ERROR_NAME_HAS_NO_OWNER) ||
      status == -ENOTCONN || status == -ECONNRESET || status == -ETIMEDOUT)
    return PLAINROOT_NOTIFICATIONS_UNAVAILABLE;
  return PLAINROOT_NOTIFICATIONS_FAILED;
}

static plainroot_notifications_result_v1 send(
    const plainroot_notification_v1 *notification, const char *desktop_entry, uint32_t *id) {
  if (id != NULL) *id = 0;
  if (notification == NULL || notification->struct_size < sizeof(*notification) ||
      notification->summary == NULL || notification->summary[0] == '\0' ||
      id == NULL || notification->expire_timeout_ms < -1 ||
      (unsigned)notification->urgency > PLAINROOT_NOTIFICATION_CRITICAL)
    return PLAINROOT_NOTIFICATIONS_INVALID_ARGUMENT;

  sd_bus *bus = NULL;
  if (sd_bus_open_user(&bus) < 0) return PLAINROOT_NOTIFICATIONS_UNAVAILABLE;

  sd_bus_message *request = NULL;
  sd_bus_message *reply = NULL;
  sd_bus_error error = SD_BUS_ERROR_NULL;
  int status = sd_bus_message_new_method_call(
      bus, &request, NOTIFICATIONS_INTERFACE, NOTIFICATIONS_PATH,
      NOTIFICATIONS_INTERFACE, "Notify");
  if (status >= 0)
    status = sd_bus_message_append(
        request, "susssas",
        notification->application != NULL ? notification->application : "",
        notification->replaces_id,
        notification->icon != NULL ? notification->icon : "",
        notification->summary, notification->body != NULL ? notification->body : "", 0);
  if (status >= 0) {
    const int urgency = (int)notification->urgency;
    status = desktop_entry == NULL || desktop_entry[0] == '\0'
        ? sd_bus_message_append(request, "a{sv}", 1, "urgency", "y", urgency)
        : sd_bus_message_append(request, "a{sv}", 2, "urgency", "y", urgency,
                                "desktop-entry", "s", desktop_entry);
  }
  if (status >= 0)
    status = sd_bus_message_append(request, "i", notification->expire_timeout_ms);
  const int message_status = status;
  if (status >= 0) status = sd_bus_call(bus, request, 5000000, &error, &reply);
  if (status >= 0) {
    status = sd_bus_message_read(reply, "u", id);
    if (status == 0 || (status > 0 && *id == 0)) status = -EBADMSG;
  }
  const plainroot_notifications_result_v1 outcome =
      message_status == -EINVAL ? PLAINROOT_NOTIFICATIONS_INVALID_ARGUMENT : result(status, &error);
  sd_bus_error_free(&error);
  sd_bus_message_unref(reply);
  sd_bus_message_unref(request);
  sd_bus_unref(bus);
  return outcome;
}

plainroot_notifications_result_v1 plainroot_notifications_send_v1(
    const plainroot_notification_v1 *notification, uint32_t *id) {
  return send(notification, NULL, id);
}

plainroot_notifications_result_v1 plainroot_notifications_send_v2(
    const plainroot_notification_v2 *notification, uint32_t *id) {
  if (notification == NULL || notification->struct_size < sizeof(*notification))
    return send(NULL, NULL, id);
  return send(&notification->base, notification->desktop_entry, id);
}

plainroot_notifications_result_v1 plainroot_notifications_close_v1(uint32_t id) {
  if (id == 0) return PLAINROOT_NOTIFICATIONS_INVALID_ARGUMENT;
  sd_bus *bus = NULL;
  if (sd_bus_open_user(&bus) < 0) return PLAINROOT_NOTIFICATIONS_UNAVAILABLE;

  sd_bus_message *request = NULL;
  sd_bus_error error = SD_BUS_ERROR_NULL;
  int status = sd_bus_message_new_method_call(
      bus, &request, NOTIFICATIONS_INTERFACE, NOTIFICATIONS_PATH,
      NOTIFICATIONS_INTERFACE, "CloseNotification");
  if (status >= 0) status = sd_bus_message_append(request, "u", id);
  if (status >= 0) status = sd_bus_call(bus, request, 5000000, &error, NULL);
  const plainroot_notifications_result_v1 outcome = result(status, &error);
  sd_bus_error_free(&error);
  sd_bus_message_unref(request);
  sd_bus_unref(bus);
  return outcome;
}
