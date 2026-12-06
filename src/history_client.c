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
  plainroot_notification_history_changed_v3_fn changed_v3;
  plainroot_notification_history_changed_v4_fn changed_v4;
  plainroot_notification_history_changed_v5_fn changed_v5;
  plainroot_notification_history_changed_v6_fn changed_v6;
  unsigned pending_version;
  unsigned snapshot_version;
  char *snapshot_owner;
  void *user_data;
};

static void release(plainroot_notification_history_watch *watch) {
  if (!g_ref_count_dec(&watch->references)) return;
  sd_bus_close_unref(watch->bus);
  g_free(watch->snapshot_owner);
  g_free(watch);
}

static int fetch_history_version(plainroot_notification_history_watch *watch, unsigned version);

static int fetch_history(plainroot_notification_history_watch *watch) {
  const unsigned version = watch->changed_v6 != NULL ? 6 : watch->changed_v5 != NULL ? 5 : watch->changed_v4 != NULL ? 4
      : watch->changed_v3 != NULL ? 3
      : watch->changed_v2 != NULL ? 2 : 1;
  return fetch_history_version(watch, version);
}

static void publish_empty(plainroot_notification_history_watch *watch) {
  g_clear_pointer(&watch->snapshot_owner, g_free);
  watch->snapshot_version = 0;
  if (watch->changed_v6 != NULL) watch->changed_v6(watch->user_data, NULL, 0);
  else if (watch->changed_v5 != NULL) watch->changed_v5(watch->user_data, NULL, 0);
  else if (watch->changed_v4 != NULL) watch->changed_v4(watch->user_data, NULL, 0);
  else if (watch->changed_v3 != NULL) watch->changed_v3(watch->user_data, NULL, 0);
  else if (watch->changed_v2 != NULL) watch->changed_v2(watch->user_data, NULL, 0);
  else watch->changed(watch->user_data, NULL, 0);
}

static int read_entry(sd_bus_message *reply, unsigned version,
                      plainroot_notification_history_entry_v6 *snapshot,
                      plainroot_notification_history_action_v1 *actions) {
  *snapshot = (plainroot_notification_history_entry_v6){
      .base.base = {.application = "", .desktop_entry = "", .category = ""},
      .unread = 1,
  };
  plainroot_notification_history_entry_v5 *value = &snapshot->base;
  plainroot_notification_history_entry_v3 *entry = &value->base.base;
  uint8_t urgency = PLAINROOT_NOTIFICATION_NORMAL;
  if (version <= 2) {
    const int status = version == 1
        ? sd_bus_message_read(reply, NOTIFICATION_HISTORY_ITEM, &entry->base.id,
                              &entry->base.summary, &entry->base.body)
        : sd_bus_message_read(reply, NOTIFICATION_HISTORY_ITEM_V2, &entry->base.id,
                              &entry->base.summary, &entry->base.body, &urgency);
    entry->base.urgency = urgency <= PLAINROOT_NOTIFICATION_CRITICAL
        ? urgency : PLAINROOT_NOTIFICATION_NORMAL;
    return status;
  }
  int status = sd_bus_message_enter_container(reply, 'r', version == 6 ? NOTIFICATION_HISTORY_FIELDS_V6 : version == 5
      ? NOTIFICATION_HISTORY_FIELDS_V5 : version == 4
      ? NOTIFICATION_HISTORY_FIELDS_V4 : NOTIFICATION_HISTORY_FIELDS_V3);
  if (status <= 0) return status;
  uint32_t width, height;
  size_t size;
  const void *rgba;
  status = sd_bus_message_read(reply, "ussyuu", &entry->base.id,
      &entry->base.summary, &entry->base.body, &urgency, &width, &height);
  if (status <= 0) return status;
  status = sd_bus_message_read_array(reply, 'y', &rgba, &size);
  if (status <= 0) return -EBADMSG;
  if (version >= 4 && sd_bus_message_read(reply, "sss", &value->base.application,
          &value->base.desktop_entry, &value->base.category) <= 0)
    return -EBADMSG;
  if (version >= 5) {
    int icon_hint;
    if (actions == NULL || sd_bus_message_read(reply, "b", &icon_hint) <= 0 ||
        sd_bus_message_enter_container(reply, 'a', "(ss)") <= 0)
      return -EBADMSG;
    value->action_icons = icon_hint != 0;
    const char *key, *label;
    while ((status = sd_bus_message_read(reply, "(ss)", &key, &label)) > 0)
      if (value->action_count < PLAINROOT_NOTIFICATION_ACTION_LIMIT_V1)
        actions[value->action_count++] = (plainroot_notification_history_action_v1){key, label};
    if (status < 0 || sd_bus_message_exit_container(reply) < 0) return -EBADMSG;
    value->actions = value->action_count > 0 ? actions : NULL;
  }
  uint8_t style = urgency == PLAINROOT_NOTIFICATION_CRITICAL
      ? PLAINROOT_NOTIFICATION_STYLE_DANGER : PLAINROOT_NOTIFICATION_STYLE_NORMAL;
  int unread = 1;
  if (version == 6 && sd_bus_message_read(reply, "tyb", &snapshot->timestamp, &style, &unread) <= 0)
    return -EBADMSG;
  snapshot->unread = unread != 0;
  if (sd_bus_message_exit_container(reply) < 0) return -EBADMSG;
  snapshot->style = style <= PLAINROOT_NOTIFICATION_STYLE_DANGER
      ? style : PLAINROOT_NOTIFICATION_STYLE_NORMAL;
  entry->base.urgency = urgency <= PLAINROOT_NOTIFICATION_CRITICAL
      ? urgency : PLAINROOT_NOTIFICATION_NORMAL;
  if (width > 0 && width <= PLAINROOT_NOTIFICATION_ICON_MAX_EXTENT_V1 &&
      height > 0 && height <= PLAINROOT_NOTIFICATION_ICON_MAX_EXTENT_V1 &&
      size == (size_t)width * height * 4)
    entry->icon = (plainroot_notification_icon_v1){width, height, rgba};
  return 1;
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

  const unsigned version = watch->pending_version;
  if (version > 1 && sd_bus_message_is_method_error(reply, SD_BUS_ERROR_UNKNOWN_PROPERTY)) {
    if (fetch_history_version(watch, version - 1) < 0) publish_empty(watch);
    return 0;
  }
  const char *array = version == 6 ? NOTIFICATION_HISTORY_SIGNATURE_V6
      : version == 5 ? NOTIFICATION_HISTORY_SIGNATURE_V5
      : version == 4 ? NOTIFICATION_HISTORY_SIGNATURE_V4
      : version == 3 ? NOTIFICATION_HISTORY_SIGNATURE_V3
      : version == 2 ? NOTIFICATION_HISTORY_SIGNATURE_V2 : NOTIFICATION_HISTORY_SIGNATURE;
  if (sd_bus_message_enter_container(reply, 'v', array) <= 0 ||
      sd_bus_message_enter_container(reply, 'a', array + 1) <= 0) {
    publish_empty(watch);
    return 0;
  }
  g_free(watch->snapshot_owner);
  watch->snapshot_owner = g_strdup(sd_bus_message_get_sender(reply));
  watch->snapshot_version = version;

  size_t count = 0;
  plainroot_notification_history_entry_v6 entry;
  if (watch->changed_v6 != NULL || watch->changed_v5 != NULL) {
    plainroot_notification_history_entry_v6 entries[PLAINROOT_NOTIFICATION_HISTORY_LIMIT_V1];
    plainroot_notification_history_action_v1 actions[PLAINROOT_NOTIFICATION_HISTORY_LIMIT_V1]
                                                   [PLAINROOT_NOTIFICATION_ACTION_LIMIT_V1];
    while (count < G_N_ELEMENTS(entries) &&
           read_entry(reply, version, &entries[count], actions[count]) > 0)
      ++count;
    if (watch->changed_v6 != NULL) {
      watch->changed_v6(watch->user_data, count == 0 ? NULL : entries, count);
    } else {
      plainroot_notification_history_entry_v5 legacy[PLAINROOT_NOTIFICATION_HISTORY_LIMIT_V1];
      for (size_t i = 0; i < count; ++i) legacy[i] = entries[i].base;
      watch->changed_v5(watch->user_data, count == 0 ? NULL : legacy, count);
    }
  } else if (watch->changed_v4 != NULL) {
    plainroot_notification_history_entry_v4 entries[PLAINROOT_NOTIFICATION_HISTORY_LIMIT_V1];
    while (count < G_N_ELEMENTS(entries) && read_entry(reply, version, &entry, NULL) > 0)
      entries[count++] = entry.base.base;
    watch->changed_v4(watch->user_data, count == 0 ? NULL : entries, count);
  } else if (watch->changed_v3 != NULL) {
    plainroot_notification_history_entry_v3 entries[PLAINROOT_NOTIFICATION_HISTORY_LIMIT_V1];
    while (count < G_N_ELEMENTS(entries) && read_entry(reply, version, &entry, NULL) > 0)
      entries[count++] = entry.base.base.base;
    watch->changed_v3(watch->user_data, count == 0 ? NULL : entries, count);
  } else if (watch->changed_v2 != NULL) {
    plainroot_notification_history_entry_v2 entries[PLAINROOT_NOTIFICATION_HISTORY_LIMIT_V1];
    while (count < G_N_ELEMENTS(entries) && read_entry(reply, version, &entry, NULL) > 0)
      entries[count++] = entry.base.base.base.base;
    watch->changed_v2(watch->user_data, count == 0 ? NULL : entries, count);
  } else {
    plainroot_notification_history_entry_v1 entries[PLAINROOT_NOTIFICATION_HISTORY_LIMIT_V1];
    while (count < G_N_ELEMENTS(entries) && read_entry(reply, version, &entry, NULL) > 0) {
      const plainroot_notification_history_entry_v2 *base = &entry.base.base.base.base;
      entries[count++] = (plainroot_notification_history_entry_v1){
          base->id, base->summary, base->body,
      };
    }
    watch->changed(watch->user_data, count == 0 ? NULL : entries, count);
  }
  return 0;
}

static int fetch_history_version(plainroot_notification_history_watch *watch, unsigned version) {
  if (watch->pending != NULL) {
    watch->fetch_again = true;
    return 0;
  }
  sd_bus_message *request = NULL;
  watch->pending_version = version;
  const char *property = version == 6 ? NOTIFICATION_HISTORY_PROPERTY_V6
      : version == 5 ? NOTIFICATION_HISTORY_PROPERTY_V5
      : version == 4 ? NOTIFICATION_HISTORY_PROPERTY_V4
      : version == 3 ? NOTIFICATION_HISTORY_PROPERTY_V3
      : version == 2 ? NOTIFICATION_HISTORY_PROPERTY_V2 : NOTIFICATION_HISTORY_PROPERTY;
  int status = sd_bus_message_new_method_call(watch->bus, &request, NOTIFICATIONS_INTERFACE,
      NOTIFICATIONS_PATH, PROPERTIES_INTERFACE, "Get");
  if (status >= 0) status = sd_bus_message_set_auto_start(request, 0);
  if (status >= 0) status = sd_bus_message_append(request, "ss",
      NOTIFICATION_HISTORY_INTERFACE, property);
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
    plainroot_notification_history_changed_v2_fn changed_v2,
    plainroot_notification_history_changed_v3_fn changed_v3,
    plainroot_notification_history_changed_v4_fn changed_v4,
    plainroot_notification_history_changed_v5_fn changed_v5,
    plainroot_notification_history_changed_v6_fn changed_v6, void *user_data) {
  if (changed == NULL && changed_v2 == NULL && changed_v3 == NULL && changed_v4 == NULL &&
      changed_v5 == NULL && changed_v6 == NULL) return NULL;
  plainroot_notification_history_watch *watch = g_try_new0(plainroot_notification_history_watch, 1);
  if (watch == NULL) return NULL;
  g_ref_count_init(&watch->references);
  watch->changed = changed;
  watch->changed_v2 = changed_v2;
  watch->changed_v3 = changed_v3;
  watch->changed_v4 = changed_v4;
  watch->changed_v5 = changed_v5;
  watch->changed_v6 = changed_v6;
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
  return create_watch(changed, NULL, NULL, NULL, NULL, NULL, user_data);
}

plainroot_notification_history_watch *plainroot_notification_history_watch_create_v2(
    plainroot_notification_history_changed_v2_fn changed, void *user_data) {
  return create_watch(NULL, changed, NULL, NULL, NULL, NULL, user_data);
}

plainroot_notification_history_watch *plainroot_notification_history_watch_create_v3(
    plainroot_notification_history_changed_v3_fn changed, void *user_data) {
  return create_watch(NULL, NULL, changed, NULL, NULL, NULL, user_data);
}

plainroot_notification_history_watch *plainroot_notification_history_watch_create_v4(
    plainroot_notification_history_changed_v4_fn changed, void *user_data) {
  return create_watch(NULL, NULL, NULL, changed, NULL, NULL, user_data);
}

plainroot_notification_history_watch *plainroot_notification_history_watch_create_v5(
    plainroot_notification_history_changed_v5_fn changed, void *user_data) {
  return create_watch(NULL, NULL, NULL, NULL, changed, NULL, user_data);
}

plainroot_notification_history_watch *plainroot_notification_history_watch_create_v6(
    plainroot_notification_history_changed_v6_fn changed, void *user_data) {
  return create_watch(NULL, NULL, NULL, NULL, NULL, changed, user_data);
}

static plainroot_notifications_result_v1 send_action(
    plainroot_notification_history_watch *watch, const char *method, uint32_t id,
    const char *key, const char *token) {
  if (watch == NULL) return PLAINROOT_NOTIFICATIONS_INVALID_ARGUMENT;
  if (id == 0 && watch->snapshot_version < 6) return PLAINROOT_NOTIFICATIONS_UNAVAILABLE;
  // IDs can be reused after daemon restart. Send only to the owner whose
  // snapshot the user saw, even if the well-known name changed since then.
  if (watch->closing || watch->source == NULL || watch->snapshot_owner == NULL ||
      watch->snapshot_owner[0] != ':')
    return PLAINROOT_NOTIFICATIONS_UNAVAILABLE;
  sd_bus_message *request = NULL;
  int status = sd_bus_message_new_method_call(watch->bus, &request, watch->snapshot_owner,
      NOTIFICATIONS_PATH, NOTIFICATION_HISTORY_INTERFACE, method);
  if (status >= 0) status = sd_bus_message_set_expect_reply(request, 0);
  if (status >= 0 && id != 0) status = key != NULL
      ? sd_bus_message_append(request, "uss", id, key, token != NULL ? token : "")
      : sd_bus_message_append(request, "u", id);
  if (status >= 0) status = sd_bus_send(watch->bus, request, NULL);
  sd_bus_message_unref(request);
  return status >= 0 ? PLAINROOT_NOTIFICATIONS_OK : PLAINROOT_NOTIFICATIONS_FAILED;
}

plainroot_notifications_result_v1 plainroot_notification_history_invoke_v1(
    plainroot_notification_history_watch *watch, uint32_t id, const char *key, const char *token) {
  if (!id || key == NULL || *key == '\0') return PLAINROOT_NOTIFICATIONS_INVALID_ARGUMENT;
  return send_action(watch, NOTIFICATION_HISTORY_INVOKE, id, key, token);
}

plainroot_notifications_result_v1 plainroot_notification_history_dismiss_v1(
    plainroot_notification_history_watch *watch, uint32_t id) {
  if (!id) return PLAINROOT_NOTIFICATIONS_INVALID_ARGUMENT;
  return send_action(watch, NOTIFICATION_HISTORY_DISMISS, id, NULL, NULL);
}

plainroot_notifications_result_v1 plainroot_notification_history_mark_read_v1(
    plainroot_notification_history_watch *watch) {
  return send_action(watch, NOTIFICATION_HISTORY_READ, 0, NULL, NULL);
}

plainroot_notifications_result_v1 plainroot_notification_history_clear_v1(
    plainroot_notification_history_watch *watch) {
  return send_action(watch, NOTIFICATION_HISTORY_CLEAR, 0, NULL, NULL);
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
