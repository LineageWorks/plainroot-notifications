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
  void *user_data;
};

static void release(plainroot_notification_history_watch *watch) {
  if (!g_ref_count_dec(&watch->references)) return;
  sd_bus_close_unref(watch->bus);
  g_free(watch);
}

static int fetch_history(plainroot_notification_history_watch *watch);

static int history_reply(sd_bus_message *reply, void *data, sd_bus_error *error) {
  (void)error;
  plainroot_notification_history_watch *watch = data;
  watch->pending = sd_bus_slot_unref(watch->pending);

  if (watch->fetch_again) {
    watch->fetch_again = false;
    if (fetch_history(watch) < 0) watch->changed(watch->user_data, NULL, 0);
    return 0;
  }

  plainroot_notification_history_entry_v1 entries[PLAINROOT_NOTIFICATION_HISTORY_LIMIT_V1];
  size_t count = 0;
  if (sd_bus_message_enter_container(reply, 'v', NOTIFICATION_HISTORY_SIGNATURE) > 0 &&
      sd_bus_message_enter_container(reply, 'a', "(uss)") > 0) {
    while (count < G_N_ELEMENTS(entries)) {
      plainroot_notification_history_entry_v1 *entry = &entries[count];
      if (sd_bus_message_read(reply, "(uss)", &entry->id, &entry->summary, &entry->body) <= 0)
        break;
      ++count;
    }
  }
  watch->changed(watch->user_data, count == 0 ? NULL : entries, count);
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
      NOTIFICATION_HISTORY_INTERFACE, NOTIFICATION_HISTORY_PROPERTY);
  if (status >= 0) status = sd_bus_call_async(watch->bus, &watch->pending, request,
                                             history_reply, watch, 3000000);
  sd_bus_message_unref(request);
  return status;
}

static int history_changed(sd_bus_message *message, void *data, sd_bus_error *error) {
  (void)message;
  (void)error;
  plainroot_notification_history_watch *watch = data;
  if (fetch_history(watch) < 0) watch->changed(watch->user_data, NULL, 0);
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
    watch->changed(watch->user_data, NULL, 0);
  }
  const gboolean keep = watch->source != NULL;
  release(watch);
  return keep;
}

plainroot_notification_history_watch *plainroot_notification_history_watch_create_v1(
    plainroot_notification_history_changed_fn changed, void *user_data) {
  if (changed == NULL) return NULL;
  plainroot_notification_history_watch *watch = g_try_new0(plainroot_notification_history_watch, 1);
  if (watch == NULL) return NULL;
  g_ref_count_init(&watch->references);
  watch->changed = changed;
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
