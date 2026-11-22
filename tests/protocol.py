"""Exercise the public API on a private session bus."""

import os
import re
import selectors
import subprocess
import sys
import time

BUS = "org.freedesktop.Notifications"
PATH = "/org/freedesktop/Notifications"
HISTORY = "org.plainroot.Notifications.History1"


def call(method, *arguments, check=True):
    return subprocess.run(
        ["gdbus", "call", "--session", "--dest", BUS,
         "--object-path", PATH, "--method", f"{BUS}.{method}", *arguments],
        capture_output=True, text=True, check=check,
    )


def owns_name():
    result = subprocess.check_output(
        ["gdbus", "call", "--session", "--dest", "org.freedesktop.DBus",
         "--object-path", "/org/freedesktop/DBus", "--method",
         "org.freedesktop.DBus.NameHasOwner", BUS], text=True,
    )
    return result.strip() == "(true,)"


def history(property_name="Entries"):
    return subprocess.check_output(
        ["gdbus", "call", "--session", "--dest", BUS, "--object-path", PATH,
         "--method", "org.freedesktop.DBus.Properties.Get", HISTORY, property_name], text=True)


def dismiss_history(id):
    subprocess.run(["gdbus", "call", "--session", "--dest", BUS, "--object-path", PATH,
                    "--method", f"{HISTORY}.Dismiss", str(id)], check=True, capture_output=True)


def returned_id(reply):
    match = re.fullmatch(r"\(uint32 ([1-9][0-9]*),\)", reply.strip())
    assert match, reply
    return int(match[1])


def launch_monitor():
    return subprocess.Popen(
        ["stdbuf", "-oL", "gdbus", "monitor", "--session", "--dest", BUS,
         "--object-path", PATH], stdout=subprocess.PIPE,
    )


def wait_for_output(monitor, fragment):
    fragment = fragment.encode()
    with selectors.DefaultSelector() as selector:
        selector.register(monitor.stdout, selectors.EVENT_READ)
        received = b""
        deadline = time.monotonic() + 4
        while fragment not in received:
            events = selector.select(max(0, deadline - time.monotonic()))
            assert events, received
            chunk = os.read(monitor.stdout.fileno(), 8192)
            assert chunk, received
            received += chunk


def main():
    daemon, notifier, *ctl = sys.argv[1:]
    with subprocess.Popen([daemon, "--headless"]) as service:
        try:
            for i in range(80):
                if owns_name():
                    break
                assert service.poll() is None
                time.sleep(0.05)
            assert subprocess.run([notifier, ""], capture_output=True).returncode == 2
            info = call("GetServerInformation")
            assert "PlainrootDE Notifications" in info.stdout and "'1.3'" in info.stdout
            assert call("GetCapabilities").stdout.strip() == "(@as [],)"
            assert history().strip() == "(<@a(uss) []>,)"
            second = subprocess.run([daemon, "--headless"], capture_output=True, timeout=4)
            assert second.returncode == 1, second
            with launch_monitor() as monitor:
                try:
                    wait_for_output(monitor, "is owned by")
                    direct = returned_id(call(
                        "Notify", "--", "Fixture", "0", "", "Summary", "Body",
                        "['default', 'Open']", "{'foreign': <(12, 15)>}", "0",
                    ).stdout)
                    notification = int(subprocess.check_output(
                        [notifier, "--print-id", "--expire-time", "0", "First", "Body"], text=True))
                    assert notification > direct

                    updated = subprocess.check_output(
                        [notifier, "--replace-id", str(notification), "--print-id",
                         "--expire-time", "0", "Updated"], text=True)
                    assert int(updated) == notification

                    subprocess.run([notifier, "--close", str(notification)], check=True)
                    wait_for_output(monitor, f"NotificationClosed (uint32 {notification}, uint32 3)")
                    assert call("CloseNotification", str(notification), check=False).returncode != 0

                    expired = int(subprocess.check_output(
                        [notifier, "--print-id", "--expire-time", "50", "Expires", "Retained body"],
                        text=True))
                    assert expired > notification
                    wait_for_output(monitor, f"NotificationClosed (uint32 {expired}, uint32 1)")
                    assert history().strip() == f"(<[(uint32 {expired}, 'Expires', 'Retained body')]>,)"
                    next_expired = int(subprocess.check_output(
                        [notifier, "--print-id", "--expire-time", "50", "--urgency", "low",
                         "Expires next"], text=True))
                    wait_for_output(monitor, f"NotificationClosed (uint32 {next_expired}, uint32 1)")
                    assert history().strip() == (
                        f"(<[(uint32 {next_expired}, 'Expires next', ''), "
                        f"({expired}, 'Expires', 'Retained body')]>,)")
                    snapshot = history("Entries2")
                    assert re.search(r"'Expires next', '', (byte )?0x00\)", snapshot), snapshot
                    assert re.search(r"'Expires', 'Retained body', (byte )?0x01\)", snapshot), snapshot
                    dismiss_history(next_expired)
                    dismiss_history(next_expired)
                    dismiss_history(direct)
                    assert history().strip() == f"(<[(uint32 {expired}, 'Expires', 'Retained body')]>,)"
                    assert "Expires next" not in history("Entries2")
                    transient = returned_id(call(
                        "Notify", "--", "Fixture", "0", "", "Transient", "",
                        "[]", "{'transient': <true>}", "50").stdout)
                    wait_for_output(monitor, f"NotificationClosed (uint32 {transient}, uint32 1)")
                    assert "Transient" not in history()

                    if ctl:
                        import json
                        missing_summary = subprocess.run(
                            [ctl[0], "notify", "send", ""], capture_output=True)
                        assert missing_summary.returncode == 2, missing_summary
                        result = subprocess.check_output(
                            [ctl[0], "--json", "notify", "send", "--replace-id", str(direct),
                             "--expire-time", "0", "From ctl"], text=True)
                        assert json.loads(result) == {"id": direct}
                        result = subprocess.check_output(
                            [ctl[0], "--json", "notify", "close", str(direct)], text=True)
                        assert json.loads(result) == {"id": direct, "closed": True}
                        wait_for_output(monitor, f"NotificationClosed (uint32 {direct}, uint32 3)")
                finally:
                    monitor.terminate()
        finally:
            service.terminate()
    assert service.returncode == 0


if __name__ == "__main__":
    main()
