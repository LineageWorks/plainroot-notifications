"""Exercise the public API on a private session bus."""

import os
from pathlib import Path
import re
import selectors
import subprocess
import sys
import tempfile
import time

BUS = "org.freedesktop.Notifications"
CONTROL = "org.plainroot.Notifications"
PATH = "/org/freedesktop/Notifications"
HISTORY = "org.plainroot.Notifications.History1"
ICON_COLOR = bytes((246, 12, 164))


def write_icon(path, color=ICON_COLOR):
    path.write_text(
        '<svg xmlns="http://www.w3.org/2000/svg" width="24" height="16" viewBox="0 0 24 16">'
        f'<rect width="24" height="16" fill="#{color.hex()}"/></svg>', encoding="utf-8")


def check_icons(notifier, theme):
    (theme / "24x24/apps").mkdir(parents=True)
    (theme / "index.theme").write_text(
        "[Icon Theme]\nName=Fixture\nDirectories=24x24/apps\n"
        "[24x24/apps]\nSize=24\nType=Fixed\n", encoding="utf-8")
    icon = theme / "24x24/apps/test notification.svg"
    write_icon(icon)
    applications = theme.parents[1] / "applications"
    applications.mkdir()
    (applications / "org.plainroot.Fixture.desktop").write_text(
        "[Desktop Entry]\nType=Application\nName=Fixture\nExec=/bin/true\n"
        "Icon=test notification\n", encoding="utf-8")
    for name, send in (
        ("themed", lambda name: subprocess.check_output(
            [notifier, "--print-id", "--expire-time", "50", "--icon", "test notification", name],
            text=True)),
        ("file-URI", lambda name: call(
            "Notify", "--", "Fixture", "0", "", name, "", "[]",
            "{'image-path': <'" + icon.as_uri() + "'>}", "50").stdout),
    ):
        reply = send(name)
        id = returned_id(reply) if reply.startswith("(") else int(reply)
        snapshot = wait_for_history(id, "Entries3")
        assert re.search(fr"'{name}', '', (byte )?0x01, uint32 64, uint32 64, \[[^]]*0xf6, 0x0c, 0xa4, 0xff",
                         snapshot), snapshot[:500]
        dismiss_history(id)

    # Two RGB rows with one padding byte between them. The data takes priority
    # over a file URI and the app icon, and missing alpha becomes opaque.
    id = returned_id(call(
        "Notify", "--", "Fixture", "0", str(icon), "RGB icon", "", "[]",
        "{'image-path': <'" + icon.as_uri() + "'>, "
        "'image-data': <(1, 2, 4, false, 8, 3, [byte 1, 2, 3, 99, 4, 5, 6])>}",
        "50").stdout)
    snapshot = wait_for_history(id, "Entries3")
    assert re.search(r"'RGB icon', '', (byte )?0x01, uint32 1, uint32 2, \[(byte )?0x01, "
                     r"0x02, 0x03, 0xff, 0x04, 0x05, 0x06, 0xff\]", snapshot), snapshot
    dismiss_history(id)

    black = "(1, 1, 3, false, 8, 3, [byte 0, 0, 0])"
    cyan = "(1, 1, 3, false, 8, 3, [byte 2, 4, 6])"
    for hints, app_icon, rgba in (
        (f"'image-data': <{cyan}>, 'image_data': <{black}>", "", "0x02, 0x04, 0x06, 0xff"),
        (f"'image_data': <{cyan}>", "", "0x02, 0x04, 0x06, 0xff"),
        (f"'icon_data': <{cyan}>", "", "0x02, 0x04, 0x06, 0xff"),
        (f"'icon_data': <{black}>", icon.as_uri(), "0xf6, 0x0c, 0xa4, 0xff"),
        (f"'image_path': <'{icon.as_uri()}'>", "", "0xf6, 0x0c, 0xa4, 0xff"),
    ):
        id = returned_id(call(
            "Notify", "--", "Fixture", "0", app_icon, "Legacy icon", "", "[]",
            "{" + hints + "}", "50").stdout)
        assert rgba in wait_for_history(id, "Entries3"), hints
        dismiss_history(id)

    id = int(subprocess.check_output(
        [notifier, "--print-id", "--expire-time", "50", "--desktop-entry",
         "org.plainroot.Fixture", "Notifier fallback"], text=True))
    assert "'org.plainroot.Fixture'" in wait_for_history(id, "Entries4")
    dismiss_history(id)

    id = returned_id(call(
        "Notify", "--", "Fixture application", "0", "", "Desktop fallback", "", "[]",
        "{'desktop-entry': <'org.plainroot.Fixture'>, 'category': <'im.received'>}", "50").stdout)
    snapshot = wait_for_history(id, "Entries4")
    assert re.search(
        r"'Desktop fallback', '', (byte )?0x01, uint32 64, uint32 64, "
        r"\[[^]]*0xf6, 0x0c, 0xa4, 0xff[^]]*\], 'Fixture application', "
        r"'org.plainroot.Fixture', 'im.received'", snapshot), snapshot[:500]
    dismiss_history(id)

    id = returned_id(call(
        "Notify", "--", "Fixture", "0", "nonexistent-fixture-icon", "Malformed icon", "", "[]",
        "{'image-data': <(900, 2, 4, false, 8, 3, [byte 1, 2, 3])>}", "50").stdout)
    snapshot = wait_for_history(id, "Entries3")
    assert re.search(r"'Malformed icon', '', (byte )?0x01, uint32 0, uint32 0, (@ay )?\[\]",
                     snapshot), snapshot
    dismiss_history(id)


def call(method, *arguments, check=True):
    return subprocess.run(
        ["gdbus", "call", "--session", "--dest", BUS,
         "--object-path", PATH, "--method", f"{BUS}.{method}", *arguments],
        capture_output=True, text=True, check=check,
    )


def owns_name(name=BUS):
    result = subprocess.check_output(
        ["gdbus", "call", "--session", "--dest", "org.freedesktop.DBus",
         "--object-path", "/org/freedesktop/DBus", "--method",
         "org.freedesktop.DBus.NameHasOwner", name], text=True,
    )
    return result.strip() == "(true,)"


def history(property_name="Entries"):
    return subprocess.check_output(
        ["gdbus", "call", "--session", "--dest", BUS, "--object-path", PATH,
         "--method", "org.freedesktop.DBus.Properties.Get", HISTORY, property_name], text=True)


def wait_for_history(id, property_name="Entries"):
    deadline = time.monotonic() + 4
    pattern = re.compile(fr"\((uint32 )?{id},")
    while time.monotonic() < deadline:
        snapshot = history(property_name)
        if pattern.search(snapshot):
            return snapshot
        time.sleep(0.025)
    raise AssertionError(f"notification {id} was not retained")


def dismiss_history(id):
    subprocess.run(["gdbus", "call", "--session", "--dest", BUS, "--object-path", PATH,
                    "--method", f"{HISTORY}.Dismiss", str(id)], check=True, capture_output=True)


def center_command(member):
    subprocess.run(["gdbus", "call", "--session", "--dest", BUS, "--object-path", PATH,
                    "--method", f"{HISTORY}.{member}"], check=True, capture_output=True)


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


def wait_for_owner(service):
    for _ in range(80):
        if owns_name(CONTROL):
            assert owns_name()
            return
        assert service.poll() is None
        time.sleep(0.05)
    raise AssertionError("notification daemon did not acquire its bus name")


def main():
    daemon, notifier, *ctl = sys.argv[1:]
    help_text = subprocess.check_output([daemon, "--help"], text=True)
    assert all(flag in help_text for flag in ("--run", "--headless", "--no-display", "--status", "--stop"))
    for args in (("--status", "--headless"), ("--stop", "--run"), ("--run", "--bogus")):
        assert subprocess.run([daemon, *args], capture_output=True, timeout=4).returncode == 2
    assert subprocess.run([daemon, "--status"], capture_output=True, timeout=4).returncode == 3
    subprocess.run([daemon, "--stop"], check=True, capture_output=True, timeout=4)
    assert not owns_name()
    with tempfile.TemporaryDirectory() as runtime:
        env = dict(os.environ, XDG_RUNTIME_DIR=runtime,
                   WAYLAND_DISPLAY=str(Path(runtime) / "missing-wayland-socket"))
        failed = subprocess.run([daemon, "--run", "--headless"], env=env, capture_output=True, timeout=4)
        assert failed.returncode == 1, failed
        assert (Path(runtime) / "plainroot-notificationsd.log").stat().st_size > 0
        assert not owns_name() and not owns_name(CONTROL)
    with (tempfile.TemporaryDirectory() as data_home,
          subprocess.Popen([daemon, "--run", "--no-display"],
                           env=dict(os.environ, XDG_DATA_HOME=data_home,
                                    XDG_STATE_HOME=data_home)) as service):
        try:
            wait_for_owner(service)
            subprocess.run([daemon, "--status"], check=True, capture_output=True, timeout=4)
            assert subprocess.run([notifier, ""], capture_output=True).returncode == 2
            info = call("GetServerInformation")
            assert "PlainrootDE Notifications" in info.stdout and "'1.3'" in info.stdout
            assert call("GetCapabilities").stdout.strip() == "(@as [],)"
            assert history().strip() == "(<@a(uss) []>,)"
            second = subprocess.run([daemon, "--run", "--no-display"], capture_output=True, timeout=4)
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
                    for unknown_id in (notification, notification + 1000):
                        assert call("Notify", "--", "Fixture", str(unknown_id), "", "Stale", "",
                                    "[]", "{}", "0", check=False).returncode != 0

                    live = returned_id(call("Notify", "--", "Fixture", "0", "",
                        "Visible in center", "", "[]", "{'category': <'transfer.complete'>}", "0").stdout)
                    danger = returned_id(call("Notify", "--", "Fixture", "0", "",
                        "Critical in center", "", "[]", "{'urgency': <byte 2>}", "25").stdout)
                    snapshot = wait_for_history(live, "Entries6")
                    assert "Visible in center" in snapshot and "Critical in center" in snapshot, snapshot
                    assert re.search(r"uint64 [1-9][0-9]+", snapshot), snapshot
                    center_command("MarkRead")
                    snapshot = history("Entries6")
                    assert "true)" not in snapshot and "Critical in center" in snapshot, snapshot
                    center_command("ClearNoncritical")
                    snapshot = history("Entries6")
                    assert "Visible in center" not in snapshot and "Critical in center" in snapshot, snapshot
                    dismiss_history(danger)
                    # Subsequent checks still exercise a live nonexpiring ID.
                    direct = returned_id(call("Notify", "--", "Fixture", "0", "", "Summary", "Body",
                        "[]", "{}", "0").stdout)

                    expired = int(subprocess.check_output(
                        [notifier, "--print-id", "--expire-time", "50", "Expires", "Retained body"],
                        text=True))
                    assert expired > notification
                    assert wait_for_history(expired).strip() == (
                        f"(<[(uint32 {expired}, 'Expires', 'Retained body')]>,)")
                    next_expired = int(subprocess.check_output(
                        [notifier, "--print-id", "--expire-time", "50", "--urgency", "low",
                         "Expires next"], text=True))
                    assert wait_for_history(next_expired).strip() == (
                        f"(<[(uint32 {next_expired}, 'Expires next', ''), "
                        f"({expired}, 'Expires', 'Retained body')]>,)")
                    snapshot = history("Entries2")
                    assert re.search(r"'Expires next', '', (byte )?0x00\)", snapshot), snapshot
                    assert re.search(r"'Expires', 'Retained body', (byte )?0x01\)", snapshot), snapshot
                    wait_for_output(monitor, f"NotificationClosed (uint32 {next_expired}, uint32 1)")
                    assert call("CloseNotification", str(next_expired), check=False).returncode != 0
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
                    check_icons(notifier, Path(data_home) / "icons/hicolor")

                    if ctl:
                        import json
                        missing_summary = subprocess.run(
                            [ctl[0], "notify", "send", ""], capture_output=True)
                        assert missing_summary.returncode == 2, missing_summary
                        stale_replace = subprocess.run(
                            [ctl[0], "--json", "notify", "send", "--replace-id", str(direct),
                             "--expire-time", "0", "Cleared earlier"], capture_output=True)
                        assert stale_replace.returncode != 0, stale_replace
                        live_ctl_id = json.loads(subprocess.check_output(
                            [ctl[0], "--json", "notify", "send", "--expire-time", "0",
                             "From ctl"], text=True))["id"]
                        result = subprocess.check_output(
                            [ctl[0], "--json", "notify", "send", "--replace-id", str(live_ctl_id),
                             "--expire-time", "0", "Updated from ctl"], text=True)
                        assert json.loads(result) == {"id": live_ctl_id}
                        result = subprocess.check_output(
                            [ctl[0], "--json", "notify", "close", str(live_ctl_id)], text=True)
                        assert json.loads(result) == {"id": live_ctl_id, "closed": True}
                        wait_for_output(monitor, f"NotificationClosed (uint32 {live_ctl_id}, uint32 3)")
                        result = subprocess.check_output(
                            [ctl[0], "--json", "notify", "send", "--desktop-entry",
                             "org.plainroot.Fixture", "--expire-time", "50", "From ctl"], text=True)
                        ctl_id = json.loads(result)["id"]
                        assert "'org.plainroot.Fixture'" in wait_for_history(ctl_id, "Entries4")

                    restored = int(subprocess.check_output(
                        [notifier, "--print-id", "--expire-time", "0", "Recover on restart"], text=True))
                    subprocess.run([daemon, "--stop"], check=True, capture_output=True, timeout=8)
                    assert service.wait(timeout=4) == 0
                    assert not owns_name() and not owns_name(CONTROL)
                    assert subprocess.run([daemon, "--status"], capture_output=True,
                                          timeout=4).returncode == 3
                    with subprocess.Popen([daemon, "--run", "--no-display"], env=dict(
                        os.environ, XDG_DATA_HOME=data_home, XDG_STATE_HOME=data_home,
                    )) as restarted:
                        try:
                            wait_for_owner(restarted)
                            assert "Recover on restart" in wait_for_history(restored)
                            assert "Transient" not in history()
                            replacement = int(subprocess.check_output(
                                [notifier, "--replace-id", str(restored), "--print-id",
                                 "--expire-time", "50", "Replaced after restart"], text=True))
                            assert replacement == restored
                            assert "Replaced after restart" in wait_for_history(restored)
                            wait_for_output(monitor, f"NotificationClosed (uint32 {restored}, uint32 1)")
                            dismiss_history(restored)
                            assert "Replaced after restart" not in history()
                            later = int(subprocess.check_output(
                                [notifier, "--print-id", "Later notification"], text=True))
                            assert later > restored
                        finally:
                            restarted.terminate()
                    assert restarted.returncode == 0
                finally:
                    monitor.terminate()
        finally:
            service.terminate()
    assert service.returncode == 0


if __name__ == "__main__":
    main()
