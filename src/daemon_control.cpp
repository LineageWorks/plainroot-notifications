#include "daemon_control.hpp"
#include "notifications.hpp"
#include "protocol.h"

#include <glib.h>
#include <systemd/sd-bus.h>

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <fcntl.h>
#include <memory>
#include <poll.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

namespace plainroot::notifications {
namespace {

using Bus = std::unique_ptr<sd_bus, decltype(&sd_bus_unref)>;
using Message = std::unique_ptr<sd_bus_message, decltype(&sd_bus_message_unref)>;

class Fd {
 public:
  explicit Fd(int fd) : fd_(fd) {}
  ~Fd() { close(); }
  Fd(const Fd &) = delete;
  Fd &operator=(const Fd &) = delete;
  int get() const { return fd_; }
  void close() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
  }
 private:
  int fd_;
};

// Keep the source descriptor above stderr even when the caller closed stdio.
int open_stream(const char *path, int flags) {
  const Fd file(open(path, flags | O_CLOEXEC, 0600));
  return file.get() < 0 ? -1 : fcntl(file.get(), F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
}

int control_error(const char *message) {
  std::fprintf(stderr, "plainroot-notificationsd: %s\n", message);
  return 1;
}

Bus open_bus() {
  sd_bus *bus = nullptr;
  if (sd_bus_open_user(&bus) >= 0)
    sd_bus_set_method_call_timeout(bus, 2 * G_USEC_PER_SEC);
  return Bus(bus, sd_bus_unref);
}

int get_owner(sd_bus *bus, const char *name, sd_bus_message **reply) {
  sd_bus_error error = SD_BUS_ERROR_NULL;
  const int status = sd_bus_call_method(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
      "org.freedesktop.DBus", "GetNameOwner", &error, reply, "s", name);
  const bool absent = sd_bus_error_has_name(&error, SD_BUS_ERROR_NAME_HAS_NO_OWNER);
  sd_bus_error_free(&error);
  return absent ? 0 : status;
}

void report_not_running() {
  std::puts(tr("plainroot-notificationsd is not running."));
}

}  // namespace

bool announce_daemon_ready(int ready_fd) {
  if (ready_fd < 0) return true;
  const char ready = 1;
  ssize_t count;
  do {
    count = send(ready_fd, &ready, sizeof(ready), MSG_NOSIGNAL);
  } while (count < 0 && errno == EINTR);
  close(ready_fd);
  return count == 1;
}

int run_detached(int (*run)(int)) {
  const char *runtime = g_getenv("XDG_RUNTIME_DIR");
  if (runtime == nullptr || !g_path_is_absolute(runtime))
    return control_error(tr("Set XDG_RUNTIME_DIR to run the notification daemon in the background."));
  const std::unique_ptr<gchar, decltype(&g_free)> log_path(
      g_build_filename(runtime, "plainroot-notificationsd.log", nullptr), g_free);
  Fd input(open_stream("/dev/null", O_RDONLY));
  Fd log(open_stream(log_path.get(), O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_NONBLOCK));
  if (input.get() < 0 || log.get() < 0)
    return control_error(tr("Could not open streams for the background notification daemon."));

  int channel[2];
  if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, channel) < 0)
    return control_error(tr("Could not detach the notification daemon."));
  Fd launcher(channel[0]);
  Fd daemon(channel[1]);
  const pid_t child = fork();
  if (child < 0) return control_error(tr("Could not detach the notification daemon."));
  if (child == 0) {
    launcher.close();
    const int ready = fcntl(daemon.get(), F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
    daemon.close();
    if (ready < 0 || setsid() < 0 || dup2(input.get(), STDIN_FILENO) < 0 ||
        dup2(log.get(), STDOUT_FILENO) < 0 || dup2(log.get(), STDERR_FILENO) < 0)
      _exit(control_error(tr("Could not detach the notification daemon.")));
    input.close();
    log.close();
    _exit(run(ready));
  }

  daemon.close();
  input.close();
  log.close();
  pollfd ready{launcher.get(), POLLIN, 0};
  int result;
  do {
    result = poll(&ready, 1, 10'000);
  } while (result < 0 && errno == EINTR);
  if (result > 0 && (ready.revents & POLLIN) != 0) {
    char state = 0;
    ssize_t count;
    do {
      count = recv(launcher.get(), &state, sizeof(state), 0);
    } while (count < 0 && errno == EINTR);
    if (count == 1 && state == 1) return 0;
  }
  kill(child, SIGKILL);
  while (waitpid(child, nullptr, 0) < 0 && errno == EINTR) {}
  // Translators: %s is the path to the daemon's log file.
  const std::unique_ptr<gchar, decltype(&g_free)> message(
      g_strdup_printf(tr("Could not start the background notification daemon. See %s."),
                      log_path.get()), g_free);
  return control_error(message.get());
}

int daemon_status() {
  const auto bus = open_bus();
  if (!bus) return control_error(tr("Could not connect to the session bus."));
  const int result = get_owner(bus.get(), NOTIFICATION_CONTROL_NAME, nullptr);
  if (result < 0) return control_error(tr("Could not determine the notification daemon status."));
  if (result == 0) {
    report_not_running();
    return 3;
  }
  std::puts(tr("plainroot-notificationsd is running."));
  return 0;
}

int stop_daemon() {
  const auto bus = open_bus();
  if (!bus) return control_error(tr("Could not connect to the session bus."));
  sd_bus_message *raw = nullptr;
  const int result = get_owner(bus.get(), NOTIFICATION_CONTROL_NAME, &raw);
  const Message reply(raw, sd_bus_message_unref);
  if (result == 0) {
    report_not_running();
    return 0;
  }
  const char *owner = nullptr;
  if (result < 0 || sd_bus_message_read(reply.get(), "s", &owner) <= 0)
    return control_error(tr("Could not determine the notification daemon status."));

  // A unique name targets this instance even if another starts during shutdown.
  const int requested = sd_bus_call_method(bus.get(), owner, NOTIFICATION_CONTROL_PATH,
      NOTIFICATION_CONTROL_INTERFACE, NOTIFICATION_CONTROL_STOP, nullptr, nullptr, "");
  const auto deadline = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
  do {
    const int remaining = get_owner(bus.get(), owner, nullptr);
    if (remaining == 0) {
      std::puts(tr("plainroot-notificationsd stopped."));
      return 0;
    }
    if (requested < 0 || remaining < 0)
      return control_error(tr("Could not stop the notification daemon."));
    g_usleep(50'000);
  } while (g_get_monotonic_time() < deadline);
  return control_error(tr("The notification daemon did not stop in time."));
}

}  // namespace plainroot::notifications
