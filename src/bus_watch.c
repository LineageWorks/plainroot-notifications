#include "bus_watch.h"

#include <poll.h>
#include <stdint.h>

typedef struct {
  GSource source;
  sd_bus *bus;
  gpointer tag;
  unsigned events;
  uint64_t deadline;
} BusWatch;

static gboolean prepare(GSource *source, gint *timeout) {
  BusWatch *watch = (BusWatch *)source;
  *timeout = -1;
  const int events = sd_bus_get_events(watch->bus);
  if (events < 0 || sd_bus_get_timeout(watch->bus, &watch->deadline) < 0) return TRUE;
  unsigned mask = G_IO_ERR | G_IO_HUP | G_IO_NVAL;
  if (events & POLLIN) mask |= G_IO_IN;
  if (events & POLLOUT) mask |= G_IO_OUT;
  if (events & POLLPRI) mask |= G_IO_PRI;
  // Updating an unchanged poll registration would keep waking the desktop.
  if (mask != watch->events) {
    g_source_modify_unix_fd(source, watch->tag, (GIOCondition)mask);
    watch->events = mask;
  }
  if (watch->deadline == UINT64_MAX) return FALSE;
  const uint64_t now = (uint64_t)g_get_monotonic_time();
  if (watch->deadline <= now) return TRUE;
  const uint64_t remaining = watch->deadline - now;
  *timeout = (gint)MIN((uint64_t)G_MAXINT, remaining / 1000 + (remaining % 1000 != 0));
  return FALSE;
}

static gboolean check(GSource *source) {
  const BusWatch *watch = (const BusWatch *)source;
  return watch->deadline <= (uint64_t)g_get_monotonic_time() ||
      g_source_query_unix_fd(source, watch->tag) != 0;
}

static gboolean dispatch(GSource *source, GSourceFunc callback, gpointer data) {
  (void)source;
  return callback(data);
}

static GSourceFuncs bus_functions = {prepare, check, dispatch, NULL, NULL, NULL};

GSource *notification_bus_watch_attach(sd_bus *bus, GSourceFunc callback, void *data) {
  const int fd = sd_bus_get_fd(bus);
  if (fd < 0) return NULL;
  GSource *source = g_source_new(&bus_functions, sizeof(BusWatch));
  BusWatch *watch = (BusWatch *)source;
  watch->bus = bus;
  watch->events = G_IO_IN;
  watch->deadline = UINT64_MAX;
  watch->tag = g_source_add_unix_fd(source, fd, G_IO_IN);
  g_source_set_callback(source, callback, data, NULL);
  if (g_source_attach(source, g_main_context_get_thread_default()) != 0) return source;
  g_source_unref(source);
  return NULL;
}
