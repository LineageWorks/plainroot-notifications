#ifndef PLAINROOT_NOTIFICATIONS_CLIENT_H
#define PLAINROOT_NOTIFICATIONS_CLIENT_H

#include <stddef.h>
#include <stdint.h>

#if defined(__GNUC__)
#define PLAINROOT_NOTIFICATIONS_API __attribute__((visibility("default")))
#else
#define PLAINROOT_NOTIFICATIONS_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  PLAINROOT_NOTIFICATIONS_OK = 0,
  PLAINROOT_NOTIFICATIONS_INVALID_ARGUMENT,
  PLAINROOT_NOTIFICATIONS_UNAVAILABLE,
  PLAINROOT_NOTIFICATIONS_FAILED,
} plainroot_notifications_result_v1;

typedef enum {
  PLAINROOT_NOTIFICATION_LOW = 0,
  PLAINROOT_NOTIFICATION_NORMAL = 1,
  PLAINROOT_NOTIFICATION_CRITICAL = 2,
} plainroot_notification_urgency_v1;

typedef struct {
  size_t struct_size;
  const char *summary;
  const char *body;
  const char *application;
  const char *icon;
  uint32_t replaces_id;
  /* -1 selects the server default; 0 requests indefinite display. */
  int32_t expire_timeout_ms;
  plainroot_notification_urgency_v1 urgency;
} plainroot_notification_v1;

/* Sends a notification to the freedesktop service on the current session bus.
 * Supply a nonempty summary. Optional strings may be null.
 * All strings are borrowed UTF-8. */
PLAINROOT_NOTIFICATIONS_API plainroot_notifications_result_v1
plainroot_notifications_send_v1(const plainroot_notification_v1 *notification,
                               uint32_t *id);

PLAINROOT_NOTIFICATIONS_API plainroot_notifications_result_v1
plainroot_notifications_close_v1(uint32_t id);

#ifdef __cplusplus
}
#endif
#endif
