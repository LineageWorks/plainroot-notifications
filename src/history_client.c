#include <plainroot/notifications/client.h>

#include "bus_watch.h"
#include "protocol.h"

#include <errno.h>
#include <stdbool.h>

#define PROPERTIES_INTERFACE "org.freedesktop.DBus.Properties"

struct plainroot_notification_history_watch {
  grefcount references;
  sd_bus *bus;
  GSource *source;
  sd_bus_slot *changes;
  sd_bus_slot *owner;
  sd_bus_slot *pending;
  bool closing;
  bool fetch_again;
  plainroot_notification_history_changed_fn changed;
  plainroot_notification_history_changed_v2_fn changed_v2;
  char *snapshot_owner;
  void *user_data;
};

static void release(plainroot_notification_history_watch *watch) {
  if (!g_ref_count_dec(&watch->references)) return;
  sd_bus_close_unref(watch->bus);
  g_free(watch->snapshot_owner);
  g_free(watch);
}

static int fetch_history(plainroot_notification_history_watch *watch);

static void publish_empty(plainroot_notification_history_watch *watch) {
  g_clear_pointer(&watch->snapshot_owner, g_free);
  if (watch->changed_v2 != NULL) watch->changed_v2(watch->user_data, NULL, 0);
  else watch->changed(watch->user_data, NULL, 0);
}

static int history_reply(sd_bus_message *reply, void *data, sd_bus_error *error) {
  (void)error;
  plainroot_notification_history_watch *watch = data;
  watch->pending = sd_bus_slot_unref(watch->pending);

  if (watch->fetch_again) {
    watch->fetch_again = false;
    if (fetch_history(watch) < 0) publish_empty(watch);
    return 0;
  }

  const bool include_urgency = watch->changed_v2 != NULL;
  const char *array = include_urgency ? NOTIFICATION_HISTORY_SIGNATURE_V2 : NOTIFICATION_HISTORY_SIGNATURE;
  const char *item = include_urgency ? NOTIFICATION_HISTORY_ITEM_V2 : NOTIFICATION_HISTORY_ITEM;
  if (sd_bus_message_enter_container(reply, 'v', array) <= 0 ||
      sd_bus_message_enter_container(reply, 'a', item) <= 0) {
    publish_empty(watch);
    return 0;
  }
  g_free(watch->snapshot_owner);
  watch->snapshot_owner = g_strdup(sd_bus_message_get_sender(reply));

  size_t count = 0;
  if (include_urgency) {
    plainroot_notification_history_entry_v2 entries[PLAINROOT_NOTIFICATION_HISTORY_LIMIT_V1];
    while (count < G_N_ELEMENTS(entries)) {
      plainroot_notification_history_entry_v2 *entry = &entries[count];
      uint8_t urgency = PLAINROOT_NOTIFICATION_NORMAL;
      if (sd_bus_message_read(reply, item, &entry->id, &entry->summary, &entry->body, &urgency) <= 0)
        break;
      entry->urgency = urgency <= PLAINROOT_NOTIFICATION_CRITICAL ? urgency : PLAINROOT_NOTIFICATION_NORMAL;
      ++count;
    }
    watch->changed_v2(watch->user_data, count == 0 ? NULL : entries, count);
  } else {
    plainroot_notification_history_entry_v1 entries[PLAINROOT_NOTIFICATION_HISTORY_LIMIT_V1];
    while (count < G_N_ELEMENTS(entries)) {
      plainroot_notification_history_entry_v1 *entry = &entries[count];
      if (sd_bus_message_read(reply, item, &entry->id, &entry->summary, &entry->body) <= 0)
        break;
      ++count;
    }
    watch->changed(watch->user_data, count == 0 ? NULL : entries, count);
  }
  return 0;
}

static int fetch_history(plainroot_notification_history_watch *watch) {
  if (watch->pending != NULL) {
    watch->fetch_again = true;
    return 0;
  }
  sd_bus_message *request = NULL;
  int status = sd_bus_message_new_method_call(watch->bus, &request, NOTIFICATIONS_INTERFACE,
      NOTIFICATIONS_PATH, PROPERTIES_INTERFACE, "Get");
  if (status >= 0) status = sd_bus_message_set_auto_start(request, 0);
  if (status >= 0) status = sd_bus_message_append(request, "ss",
      NOTIFICATION_HISTORY_INTERFACE, watch->changed_v2 != NULL ? NOTIFICATION_HISTORY_PROPERTY_V2
                                                              : NOTIFICATION_HISTORY_PROPERTY);
  if (status >= 0) status = sd_bus_call_async(watch->bus, &watch->pending, request,
                                             history_reply, watch, 3000000);
  sd_bus_message_unref(request);
  return status;
}

static int history_changed(sd_bus_message *message, void *data, sd_bus_error *error) {
  (void)message;
  (void)error;
  plainroot_notification_history_watch *watch = data;
  if (fetch_history(watch) < 0) publish_empty(watch);
  return 0;
}

static gboolean dispatch(gpointer data) {
  plainroot_notification_history_watch *watch = data;
  g_ref_count_inc(&watch->references);
  int status = 0;
  for (unsigned count = 0; count < 32 && !watch->closing; ++count) {
    status = sd_bus_process(watch->bus, NULL);
    if (status <= 0 && status != -EINTR) break;
  }
  if (status < 0 && status != -EINTR && !watch->closing) {
    g_source_unref(watch->source);
    watch->source = NULL;
    publish_empty(watch);
  }
  const gboolean keep = watch->source != NULL;
  release(watch);
  return keep;
}

static plainroot_notification_history_watch *create_watch(
    plainroot_notification_history_changed_fn changed,
    plainroot_notification_history_changed_v2_fn changed_v2, void *user_data) {
  if (changed == NULL && changed_v2 == NULL) return NULL;
  plainroot_notification_history_watch *watch = g_try_new0(plainroot_notification_history_watch, 1);
  if (watch == NULL) return NULL;
  g_ref_count_init(&watch->references);
  watch->changed = changed;
  watch->changed_v2 = changed_v2;
  watch->user_data = user_data;
  if (sd_bus_open_user(&watch->bus) < 0 ||
      sd_bus_add_match_async(watch->bus, &watch->changes,
          "type='signal',sender='" NOTIFICATIONS_INTERFACE "',path='" NOTIFICATIONS_PATH
          "',interface='" PROPERTIES_INTERFACE "',member='PropertiesChanged',arg0='"
          NOTIFICATION_HISTORY_INTERFACE "'", history_changed, NULL, watch) < 0 ||
      sd_bus_add_match_async(watch->bus, &watch->owner,
          "type='signal',sender='org.freedesktop.DBus',path='/org/freedesktop/DBus',"
          "interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='"
          NOTIFICATIONS_INTERFACE "'", history_changed, NULL, watch) < 0 ||
      fetch_history(watch) < 0 ||
      (watch->source = notification_bus_watch_attach(watch->bus, dispatch, watch)) == NULL) {
    plainroot_notification_history_watch_destroy_v1(watch);
    return NULL;
  }
  return watch;
}

plainroot_notification_history_watch *plainroot_notification_history_watch_create_v1(
    plainroot_notification_history_changed_fn changed, void *user_data) {
  return create_watch(changed, NULL, user_data);
}

plainroot_notification_history_watch *plainroot_notification_history_watch_create_v2(
    plainroot_notification_history_changed_v2_fn changed, void *user_data) {
  return create_watch(NULL, changed, user_data);
}

plainroot_notifications_result_v1 plainroot_notification_history_dismiss_v1(
    plainroot_notification_history_watch *watch, uint32_t id) {
  if (watch == NULL || id == 0) return PLAINROOT_NOTIFICATIONS_INVALID_ARGUMENT;
  // IDs can be reused after daemon restart. Send only to the owner whose
  // snapshot the user saw, even if the well-known name changed since then.
  if (watch->closing || watch->source == NULL || watch->snapshot_owner == NULL ||
      watch->snapshot_owner[0] != ':')
    return PLAINROOT_NOTIFICATIONS_UNAVAILABLE;
  sd_bus_message *request = NULL;
  int status = sd_bus_message_new_method_call(watch->bus, &request, watch->snapshot_owner,
      NOTIFICATIONS_PATH, NOTIFICATION_HISTORY_INTERFACE, NOTIFICATION_HISTORY_DISMISS);
  if (status >= 0) status = sd_bus_message_set_expect_reply(request, 0);
  if (status >= 0) status = sd_bus_message_append(request, "u", id);
  if (status >= 0) status = sd_bus_send(watch->bus, request, NULL);
  sd_bus_message_unref(request);
  return status >= 0 ? PLAINROOT_NOTIFICATIONS_OK : PLAINROOT_NOTIFICATIONS_FAILED;
}

void plainroot_notification_history_watch_destroy_v1(plainroot_notification_history_watch *watch) {
  if (watch == NULL) return;
  watch->closing = true;
  if (watch->source != NULL) {
    g_source_destroy(watch->source);
    g_source_unref(watch->source);
    watch->source = NULL;
  }
  sd_bus_slot_unref(watch->pending);
  sd_bus_slot_unref(watch->owner);
  sd_bus_slot_unref(watch->changes);
  release(watch);
}
