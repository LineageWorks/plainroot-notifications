#pragma once

namespace plainroot::notifications {

int daemon_status();
int stop_daemon();
int run_detached(int (*run)(int ready_fd));
bool announce_daemon_ready(int ready_fd);

}  // namespace plainroot::notifications
