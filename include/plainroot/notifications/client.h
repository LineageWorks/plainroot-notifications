/**
 * @file
 * @brief Freedesktop notification requests, capabilities, and event subscriptions.
 *
 * Use the typed client to submit notifications and observe close and action
 * events. Feature-dependent behavior can be discovered using the notification
 * server's capabilities.
 */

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
  /** -1 selects the server default; 0 requests indefinite display. */
  int32_t expire_timeout_ms;
  plainroot_notification_urgency_v1 urgency;
} plainroot_notification_v1;

/** Sends a notification to the freedesktop service on the current session bus.
 * Supply a nonempty summary. Optional strings may be null.
 * All strings are borrowed UTF-8. */
PLAINROOT_NOTIFICATIONS_API plainroot_notifications_result_v1
plainroot_notifications_send_v1(const plainroot_notification_v1 *notification,
                               uint32_t *id);

typedef struct {
  size_t struct_size;
  plainroot_notification_v1 base;
  /** Optional desktop file ID, without the .desktop suffix. */
  const char *desktop_entry;
} plainroot_notification_v2;

PLAINROOT_NOTIFICATIONS_API plainroot_notifications_result_v1
plainroot_notifications_send_v2(const plainroot_notification_v2 *notification,
                               uint32_t *id);

PLAINROOT_NOTIFICATIONS_API plainroot_notifications_result_v1
plainroot_notifications_close_v1(uint32_t id);

enum {
  PLAINROOT_NOTIFICATION_MARKUP_BOLD = 1u << 0,
  PLAINROOT_NOTIFICATION_MARKUP_ITALIC = 1u << 1,
  PLAINROOT_NOTIFICATION_MARKUP_UNDERLINE = 1u << 2,
};

typedef struct {
  const char *text;
  size_t length;
  uint32_t style;
} plainroot_notification_markup_span_v1;

typedef void (*plainroot_notification_markup_fn)(
    void *user_data, const plainroot_notification_markup_span_v1 *spans, size_t count);

/** Parse one notification body and call the visitor once. It borrows the
 * spans and strings until it returns. Malformed or overly complex markup
 * falls back to literal text. Tabs and unsupported controls are normalized
 * for display. This call performs no resource IO. */
PLAINROOT_NOTIFICATIONS_API plainroot_notifications_result_v1
plainroot_notification_markup_visit_v1(const char *body, size_t length,
                                     plainroot_notification_markup_fn visit, void *user_data);

enum {
  PLAINROOT_NOTIFICATION_BODY_TEXT = 0,
  PLAINROOT_NOTIFICATION_BODY_LINK = 1,
  PLAINROOT_NOTIFICATION_BODY_IMAGE = 2,
};

typedef struct {
  plainroot_notification_markup_span_v1 base;
  uint32_t kind;
  /** Link URI or absolute local image path. NULL for ordinary text. */
  const char *target;
  uint32_t link_group;
} plainroot_notification_markup_span_v2;

typedef void (*plainroot_notification_markup_v2_fn)(
    void *user_data, const plainroot_notification_markup_span_v2 *spans, size_t count);

/** V2 preserves validated link destinations and image references. Image text
 * is its alternative text. V2 has the same lifetime and IO rules as V1. */
PLAINROOT_NOTIFICATIONS_API plainroot_notifications_result_v1
plainroot_notification_markup_visit_v2(const char *body, size_t length,
                                     plainroot_notification_markup_v2_fn visit, void *user_data);

enum {
  PLAINROOT_NOTIFICATION_HISTORY_LIMIT_V1 = 64,
  PLAINROOT_NOTIFICATION_ACTION_LIMIT_V1 = 32,
};

typedef struct plainroot_notification_history_watch plainroot_notification_history_watch;

typedef struct {
  uint32_t id;
  const char *summary;
  const char *body;
} plainroot_notification_history_entry_v1;

typedef void (*plainroot_notification_history_changed_fn)(
    void *user_data, const plainroot_notification_history_entry_v1 *entries, size_t count);

typedef struct {
  uint32_t id;
  const char *summary;
  const char *body;
  plainroot_notification_urgency_v1 urgency;
} plainroot_notification_history_entry_v2;

typedef void (*plainroot_notification_history_changed_v2_fn)(
    void *user_data, const plainroot_notification_history_entry_v2 *entries, size_t count);

/** Delivers the newest-first session history asynchronously, including an
 * empty snapshot when no compatible daemon is available. The callback runs
 * on the creating thread's GLib main context. It borrows entries and strings
 * until it returns. Watching does not start a notification daemon. */
PLAINROOT_NOTIFICATIONS_API plainroot_notification_history_watch *
plainroot_notification_history_watch_create_v1(
    plainroot_notification_history_changed_fn changed, void *user_data);
/** V2 includes the urgency of each entry. */
PLAINROOT_NOTIFICATIONS_API plainroot_notification_history_watch *
plainroot_notification_history_watch_create_v2(
    plainroot_notification_history_changed_v2_fn changed, void *user_data);

#define PLAINROOT_NOTIFICATION_ICON_MAX_EXTENT_V1 64U

typedef struct {
  uint32_t width;
  uint32_t height;
  /** Packed, straight-alpha RGBA8. NULL when no icon is available. */
  const uint8_t *rgba;
} plainroot_notification_icon_v1;

typedef struct {
  plainroot_notification_history_entry_v2 base;
  plainroot_notification_icon_v1 icon;
} plainroot_notification_history_entry_v3;

typedef void (*plainroot_notification_history_changed_v3_fn)(
    void *user_data, const plainroot_notification_history_entry_v3 *entries, size_t count);

/** V3 also borrows the icon pixels until the callback returns. Older V2
 * daemons continue to provide entries with empty icons. */
PLAINROOT_NOTIFICATIONS_API plainroot_notification_history_watch *
plainroot_notification_history_watch_create_v3(
    plainroot_notification_history_changed_v3_fn changed, void *user_data);

typedef struct {
  plainroot_notification_history_entry_v3 base;
  const char *application;
  const char *desktop_entry;
  const char *category;
} plainroot_notification_history_entry_v4;

typedef void (*plainroot_notification_history_changed_v4_fn)(
    void *user_data, const plainroot_notification_history_entry_v4 *entries, size_t count);

/** V4 includes optional sender metadata as borrowed, possibly empty strings. */
PLAINROOT_NOTIFICATIONS_API plainroot_notification_history_watch *
plainroot_notification_history_watch_create_v4(
    plainroot_notification_history_changed_v4_fn changed, void *user_data);

typedef struct {
  const char *key;
  const char *label;
} plainroot_notification_history_action_v1;

typedef struct {
  plainroot_notification_history_entry_v4 base;
  const plainroot_notification_history_action_v1 *actions;
  size_t action_count;
  uint32_t action_icons;
} plainroot_notification_history_entry_v5;

typedef void (*plainroot_notification_history_changed_v5_fn)(
    void *user_data, const plainroot_notification_history_entry_v5 *entries, size_t count);

/** V5 also delivers actions from live history entries. Action keys and labels
 * are borrowed for the duration of the snapshot callback. */
PLAINROOT_NOTIFICATIONS_API plainroot_notification_history_watch *
plainroot_notification_history_watch_create_v5(
    plainroot_notification_history_changed_v5_fn changed, void *user_data);

typedef enum {
  PLAINROOT_NOTIFICATION_STYLE_NORMAL = 0,
  PLAINROOT_NOTIFICATION_STYLE_INFO,
  PLAINROOT_NOTIFICATION_STYLE_DANGER,
} plainroot_notification_style_v1;

typedef struct {
  plainroot_notification_history_entry_v5 base;
  /** Unix time in seconds, or zero if unavailable. */
  uint64_t timestamp;
  plainroot_notification_style_v1 style;
  uint32_t unread;
} plainroot_notification_history_entry_v6;

typedef void (*plainroot_notification_history_changed_v6_fn)(
    void *user_data, const plainroot_notification_history_entry_v6 *entries, size_t count);

/** Includes live non-transient notifications and retained history, newest first.
 * Older daemons provide history with a zero timestamp and inferred style. */
PLAINROOT_NOTIFICATIONS_API plainroot_notification_history_watch *
plainroot_notification_history_watch_create_v6(
    plainroot_notification_history_changed_v6_fn changed, void *user_data);
/** Mark retained and live entries read without closing them. */
PLAINROOT_NOTIFICATIONS_API plainroot_notifications_result_v1
plainroot_notification_history_mark_read_v1(plainroot_notification_history_watch *watch);
/** Dismiss the service's current noncritical entries. Critical entries are
 * checked by the service at the time it handles the request. */
PLAINROOT_NOTIFICATIONS_API plainroot_notifications_result_v1
plainroot_notification_history_clear_v1(plainroot_notification_history_watch *watch);

/** Queue an action from the latest snapshot. A compositor token is optional. */
PLAINROOT_NOTIFICATIONS_API plainroot_notifications_result_v1
plainroot_notification_history_invoke_v1(
    plainroot_notification_history_watch *watch, uint32_t id, const char *key,
    const char *activation_token);

/** Queue a dismissal on the creating thread for an ID from this watch's latest
 * snapshot. The daemon publishes the resulting list normally. This is a
 * no-op if the entry has already been removed. */
PLAINROOT_NOTIFICATIONS_API plainroot_notifications_result_v1
plainroot_notification_history_dismiss_v1(plainroot_notification_history_watch *watch, uint32_t id);
/** Call on the creating thread. No further callbacks are delivered. */
PLAINROOT_NOTIFICATIONS_API void plainroot_notification_history_watch_destroy_v1(
    plainroot_notification_history_watch *watch);

#ifdef __cplusplus
}
#endif
#endif
