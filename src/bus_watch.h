#ifndef PLAINROOT_NOTIFICATIONS_BUS_WATCH_H
#define PLAINROOT_NOTIFICATIONS_BUS_WATCH_H

#include <glib.h>
#include <systemd/sd-bus.h>

G_BEGIN_DECLS

GSource *notification_bus_watch_attach(sd_bus *bus, GSourceFunc dispatch, void *data);

G_END_DECLS

#endif
