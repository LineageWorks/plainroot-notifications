#include "../src/protocol.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <systemd/sd-bus.h>

struct Action {
  uint32_t id;
  const char *key;
  bool invoked;
};

static int invoked(sd_bus_message *message, void *data, sd_bus_error *error) {
  (void)error;
  struct Action *action = data;
  uint32_t id;
  const char *key;
  if (sd_bus_message_read(message, "us", &id, &key) > 0 &&
      id == action->id && strcmp(key, action->key) == 0)
    action->invoked = true;
  return 0;
}

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  const bool resident = strcmp(argv[1], "resident") == 0;
  const char *key = resident ? "default" : "plainroot-history-open";
  struct Action action = {.key = key};
  sd_bus *bus = NULL;
  sd_bus_message *reply = NULL;
  int status = sd_bus_open_user(&bus);
  if (status >= 0)
    status = sd_bus_match_signal(bus, NULL, NOTIFICATIONS_INTERFACE, NOTIFICATIONS_PATH,
                                NOTIFICATIONS_INTERFACE, "ActionInvoked", invoked, &action);
  if (status >= 0)
    status = sd_bus_call_method(bus, NOTIFICATIONS_INTERFACE, NOTIFICATIONS_PATH,
        NOTIFICATIONS_INTERFACE, "Notify", NULL, &reply, NOTIFICATIONS_REQUEST,
        "", 0U, "", resident ? "Resident fixture" : "Retained action fixture", "",
        2, key, "Open", 2, "resident", "b", (int)resident,
        "action-icons", "b", (int)!resident, resident ? 1500 : -1);
  if (status >= 0)
    status = sd_bus_message_read(reply, "u", &action.id) > 0 && action.id != 0 ? 0 : -1;
  sd_bus_message_unref(reply);
  if (status >= 0) {
    printf("%" PRIu32 "\n", action.id);
    fflush(stdout);
    while (!action.invoked) {
      status = sd_bus_process(bus, NULL);
      if (status < 0 || (status == 0 && sd_bus_wait(bus, 20000000) <= 0)) break;
    }
    if (action.invoked) printf("%s\n", key);
  }
  sd_bus_flush_close_unref(bus);
  return action.invoked ? 0 : 1;
}
