"""Exercise missed notifications in the panel on a private Wayland session."""

import gettext
import os
from pathlib import Path
import subprocess
import sys
import time

from gi.repository import Gio, GLib

from protocol import BUS, ICON_COLOR, call, dismiss_history, history, owns_name, wait_for_output, write_icon
from wayland_live import (
    BODY_IMAGE_COLOR, LINK_URI, action_signals, count_pixels, hypr, image_link_point, link_fixture,
    pixel_center, wait_for,
)

HISTORY_ACTION_COLOR = bytes((25, 154, 220))


class PanelAccessibility:
    registry = ("org.a11y.atspi.Registry", "/org/a11y/atspi/accessible/root")
    accessible = "org.a11y.atspi.Accessible"
    properties = "org.freedesktop.DBus.Properties"

    def __init__(self):
        session = Gio.bus_get_sync(Gio.BusType.SESSION)
        bus = ("org.a11y.Bus", "/org/a11y/bus")
        session.call_sync(*bus, self.properties, "Set",
                          GLib.Variant("(ssv)", ("org.a11y.Status", "IsEnabled",
                                                 GLib.Variant("b", True))),
                          None, Gio.DBusCallFlags.NONE, 3000, None)
        address, = session.call_sync(*bus, "org.a11y.Bus", "GetAddress", None, None,
                                     Gio.DBusCallFlags.NONE, 3000, None).unpack()
        self.bus = Gio.DBusConnection.new_for_address_sync(address,
            Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT |
            Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION, None, None)

    def call(self, node, interface, method, parameters=None):
        return self.bus.call_sync(*node, interface, method, parameters, None,
                                  Gio.DBusCallFlags.NONE, 400, None).unpack()

    def property(self, node, name):
        return self.call(node, self.properties, "Get",
                         GLib.Variant("(ss)", (self.accessible, name)))[0]

    def children(self, node):
        return self.call(node, self.accessible, "GetChildren")[0]

    def walk(self, node):
        yield node
        for child in self.children(node):
            yield from self.walk(child)

    def find(self, pid, name, description=None):
        dbus = ("org.freedesktop.DBus", "/org/freedesktop/DBus")
        for application in self.children(self.registry):
            try:
                owner, = self.call(dbus, dbus[0], "GetConnectionUnixProcessID",
                                   GLib.Variant("(s)", (application[0],)))
                if owner == pid:
                    return next((node for node in self.walk(application)
                                 if self.property(node, "Name") == name and
                                 (description is None or self.property(node, "Description") == description)), None)
            except GLib.Error:
                continue
        return None

    def bounds(self, node):
        return self.call(node, "org.a11y.atspi.Component", "GetExtents",
                         GLib.Variant("(u)", (1,)))[0]

    def focused(self, node):
        state, = self.call(node, self.accessible, "GetState")
        return bool(state[0] & (1 << 12))


def main():
    runtime = os.environ.get("XDG_RUNTIME_DIR")
    assert runtime and runtime == os.environ.get("PLAINROOT_DEBUG_SESSION_RUNTIME_DIR")
    build, language = Path(sys.argv[1]).resolve(), sys.argv[2]
    root = Path(__file__).resolve().parents[2]
    notifications = build / "plainroot-notifications"
    panel_build = build / "plainroot-panel"
    keyboard = panel_build / "plainroot-panel-virtual-keyboard"
    locale = root / "scripts/run-localized.sh"
    consumers_build = Path(os.environ["PLAINROOT_CONSUMERS_BUILD_ROOT"])
    pointer = consumers_build / "plainroot-editor/plainroot-editor-virtual-pointer"
    monitor = hypr("monitors")[0]
    width, height = monitor["width"], monitor["height"]
    rtl = language in ("ar", "he")
    translate = gettext.translation("plainroot-panel", panel_build / "po",
                                    languages=[language], fallback=True).gettext
    accessibility = PanelAccessibility()
    menu_width = min(440, width - 22)
    icon = Path(runtime) / "missed notification.svg"
    write_icon(icon)
    rich_body, link_log, panel_env = link_fixture(runtime, "history")
    action_theme = Path(runtime) / "history-action-theme"
    action_icons = action_theme / "icons/hicolor/24x24/actions"
    action_icons.mkdir(parents=True)
    (action_icons.parent.parent / "index.theme").write_text(
        "[Icon Theme]\nName=Fixture\nDirectories=24x24/actions\n"
        "[24x24/actions]\nSize=24\nType=Fixed\n", encoding="utf-8")
    write_icon(action_icons / "plainroot-history-open.svg", HISTORY_ACTION_COLOR)
    panel_env["XDG_DATA_DIRS"] = str(action_theme) + ":" + os.environ.get(
        "XDG_DATA_DIRS", "/usr/local/share:/usr/share")

    def layer(namespace):
        levels = hypr("layers")[monitor["name"]]["levels"]
        return next((entry for entries in levels.values() for entry in entries
                     if entry["namespace"] == namespace and entry["h"] > 0), None)

    def popup():
        return layer("org.plainroot.Notifications")

    def menu_geometry():
        left = 0 if rtl else width - menu_width
        return f"{left},240 {menu_width}x{min(height, 540) - 240}"

    def menu_view():
        return subprocess.check_output(["grim", "-g", menu_geometry(), "-"])

    def badge_count():
        button = accessibility.find(panel.pid, translate("Notifications"))
        if button is None:
            return None
        description = accessibility.property(button, "Description")
        digits = "".join(character for character in description if character.isdecimal())
        return int(digits) if digits else 0

    def empty_center():
        return accessibility.find(panel.pid, translate("No notifications")) is not None

    def dismiss_button(summary):
        return accessibility.find(panel.pid, translate("Dismiss notification"), summary)

    def position_in_center(node, toward_end=False):
        x, y, w, h = accessibility.bounds(node)
        center = layer("org.plainroot.Panel.ControlCenter")
        offset = (6 if rtl else w - 6) if toward_end else w // 2
        return center["x"] + x + offset, center["y"] + y + h // 2

    def row_color(summary):
        button = dismiss_button(summary)
        if button is None:
            return None
        x, y = position_in_center(accessibility.property(button, "Parent"), toward_end=True)
        sample = subprocess.check_output(["grim", "-s", "1", "-t", "ppm", "-g", f"{x},{y} 1x1", "-"])
        assert sample.startswith(b"P6\n1 1\n255\n"), sample
        return tuple(sample[-3:])

    def click(x, y):
        subprocess.run([pointer, str(x), str(y), str(width), str(height)], check=True)

    def move(x, y):
        position = f"x={monitor['x'] + x},y={monitor['y'] + y}"
        reply = subprocess.check_output(
            ["hyprctl", "dispatch", f"hl.dsp.cursor.move({{{position}}})"], text=True)
        assert reply.strip() == "ok", reply

    def send(timeout, summary, *body, urgency="normal", app_icon="", application=""):
        return int(subprocess.check_output([notifications / "plainroot-notify", "--print-id",
            "--expire-time", str(timeout), "--urgency", urgency, "--icon", app_icon,
            "--app-name", application,
            summary, *body], text=True))

    def wait_for_expiry(summary):
        wait_for(popup, f"{summary} did not appear")
        wait_for(lambda: not popup(), f"{summary} did not expire")

    def expire(summary, *body, app_icon=""):
        move(width // 2, height - 4)
        send(800, summary, *body, app_icon=app_icon)
        wait_for_expiry(summary)

    def toggle_menu():
        click(26 if rtl else width - 26, 18)

    with subprocess.Popen([locale, language, panel_build / "po", panel_build / "plainroot-panel",
                           "--config", root / "plainroot-panel/examples/config.lua"], env=panel_env) as panel:
        try:
            wait_for(lambda: layer("org.plainroot.Panel"), "panel did not start")
            subprocess.run(["hyprctl", "dismissnotify"], check=True, stdout=subprocess.DEVNULL)
            assert not owns_name(), "watching history started a daemon"
            desktop = menu_view()
            toggle_menu()
            wait_for(empty_center, "the accessible empty notification tab did not appear")
            empty = menu_view()
            wait_for(lambda: badge_count() == 0, "the empty center did not have an accessible notification button")

            daemon_env = dict(os.environ, XDG_STATE_HOME=str(Path(runtime) / "notification-history-state"))
            with subprocess.Popen([locale, language, notifications / "po",
                                   notifications / "plainroot-notificationsd", "--run"], env=daemon_env) as daemon:
                try:
                    wait_for(owns_name, "daemon did not start")
                    plain_id = send(800, "Missed notification", "Markup history sample",
                                    app_icon=icon.as_uri(), application="Fixture application")
                    wait_for(lambda: "Fixture application" in history("Entries4"),
                             "the history entry did not retain its sender label")
                    plain_view = wait_for(lambda: (current := menu_view()) not in (empty, desktop) and current,
                                          "plain history entry did not render")
                    dismiss_history(plain_id)
                    wait_for(lambda: empty_center() and badge_count() == 0,
                             "plain history entry did not clear")
                    markup_id = send(800, "Missed notification", "<b><i><u>Markup history sample</u></i></b>",
                                     app_icon=icon.as_uri(), application="Fixture application")
                    wait_for(lambda: "Markup history sample" in history(), "styled history entry did not expire")
                    styled_view = wait_for(lambda: (current := menu_view()) not in (empty, desktop) and current,
                                           "styled history entry did not render")
                    assert plain_view != styled_view, "markup had no effect in the panel"
                    dismiss_history(markup_id)
                    wait_for(lambda: empty_center() and badge_count() == 0,
                             "styled history entry did not clear")
                    rich_id = send(800, "Linked history", rich_body)
                    wait_for(lambda: "Linked history" in history(),
                             "notification with a linked body did not expire")
                    point = wait_for(lambda: image_link_point(menu_geometry()),
                                     "the local image did not render inside a history row")
                    assert link_log.read_text() == ""
                    click(*point)
                    wait_for(lambda: link_log.read_text().splitlines() == [LINK_URI],
                             "the history link did not open on click")
                    dismiss_history(rich_id)
                    wait_for(lambda: "Linked history" not in history() and
                             count_pixels(menu_geometry(), BODY_IMAGE_COLOR) == 0,
                             "linked history entry did not clear")
                    with subprocess.Popen(
                        ["dbus-monitor", "--session", "--monitor", f"type='signal',interface='{BUS}'"],
                        stdout=subprocess.PIPE,
                    ) as wire:
                        try:
                            wait_for_output(wire, "member=NameAcquired")
                            with subprocess.Popen(
                                [notifications / "plainroot-notification-action-fixture", "retained"],
                                stdout=subprocess.PIPE, text=True,
                            ) as sender:
                                try:
                                    wait_for(lambda: "plainroot-history-open" in history("Entries5"),
                                             "the sender action was lost after the popup timed out")
                                    point = wait_for(lambda: pixel_center(menu_geometry(),
                                        lambda rgb: rgb == HISTORY_ACTION_COLOR),
                                        "the retained action icon did not render")
                                    click(*point)
                                    response, _ = sender.communicate(timeout=5)
                                    id_text, key = response.splitlines()
                                    assert key == "plainroot-history-open" and sender.returncode == 0
                                    wait_for(lambda: "plainroot-history-open" not in history("Entries5"),
                                             "invoking the retained action did not clear its history")
                                finally:
                                    if sender.poll() is None:
                                        sender.terminate()
                        finally:
                            wire.terminate()
                        wire_output, _ = wire.communicate(timeout=4)
                        action_signals(wire_output.decode(), int(id_text), key)
                    expire("Missed notification", "A wrapped message. إشعار התראה " * 8,
                           app_icon=icon.as_uri())
                    assert "Missed notification" in history()
                    first = wait_for(lambda: (current := menu_view()) not in (empty, desktop) and current,
                                     "open notification tab did not receive the first entry")
                    wait_for(lambda: badge_count() == 1,
                             "the first notification did not show the count badge")
                    normal_row_color = wait_for(lambda: row_color("Missed notification"),
                                                "the normal row did not expose its bounds")
                    wait_for(lambda: count_pixels(menu_geometry(), ICON_COLOR) > 100,
                             "the expired notification lost its icon in the open panel")

                    click(width // 2, height - 4)
                    wait_for(lambda: menu_view() == desktop, "the panel menu did not close")

                    hovered = send(1800, "Hovered popup", "The timeout resumes after pointer leave.")
                    notice = wait_for(popup, "popup for hover missing")
                    move(notice["x"] + notice["w"] // 2 - monitor["x"],
                         notice["y"] + notice["h"] // 2 - monitor["y"])
                    time.sleep(2)
                    assert popup() and "Hovered popup" not in history(), "hover did not pause timeout"
                    move(width // 2, height - 4)
                    wait_for(lambda: not popup() and "Hovered popup" in history(),
                             "hovered popup did not expire into history after pointer leave")
                    assert call("CloseNotification", str(hovered), check=False).returncode != 0
                    dismiss_history(hovered)

                    dismissed = send(4000, "Dismissed popup")
                    notice = wait_for(popup, "popup for dismissal missing")
                    click(notice["x"] + (36 if rtl else notice["w"] - 36), notice["y"] + 30)
                    wait_for(lambda: not popup(), "dismiss button did not close its popup")
                    assert call("CloseNotification", str(dismissed), check=False).returncode != 0
                    assert "Dismissed popup" not in history()

                    move(width // 2, height - 4)
                    call("Notify", "--", "Fixture", "0", "", "Latest missed notification", "",
                         "[]", "{'category': <'transfer.complete'>}", "800")
                    wait_for_expiry("Latest missed notification")
                    stored = history()
                    assert stored.index("Latest missed notification") < stored.index("Missed notification")
                    toggle_menu()
                    wait_for(lambda: menu_view() not in (desktop, empty, first),
                             "reopened tab did not show the latest missed notification")
                    wait_for(lambda: badge_count() == 2,
                             "the count badge did not update after a second notification")
                    wait_for(lambda: (current := row_color("Latest missed notification")) and
                             current != normal_row_color and current[2] > current[0],
                             "the transfer-complete row did not take the theme's Info color")
                    wait_for(lambda: count_pixels(menu_geometry(), ICON_COLOR) > 100,
                             "reopening the panel did not restore the notification icon")

                    dismiss_latest = wait_for(lambda: dismiss_button("Latest missed notification"),
                                              "the latest row did not expose its dismiss button")
                    assert accessibility.call(dismiss_latest, "org.a11y.atspi.Component", "GrabFocus")[0]
                    x, y = position_in_center(dismiss_latest)
                    click(x - monitor["x"], y - monitor["y"])
                    wait_for(lambda: "Latest missed notification" not in history(),
                             "the row's close button did not remove it from daemon history")
                    assert "Missed notification" in history()
                    wait_for(lambda: badge_count() == 1,
                             "dismissing one row did not decrease the badge count")
                    wait_for(lambda: (button := dismiss_button("Missed notification")) and
                             accessibility.focused(button), "the next dismiss button did not regain focus")
                    subprocess.run([keyboard, "enter"], check=True)
                    wait_for(lambda: "Missed notification" not in history(),
                             "keyboard focus did not move to the next close button after dismissal")
                    wait_for(lambda: empty_center() and badge_count() == 0,
                             "dismissing the last row did not restore the empty tab and badge")

                    expire("Missed before daemon exit")
                    wait_for(lambda: badge_count() == 1,
                             "the badge did not return after another expiry")
                    mark_read = wait_for(lambda: accessibility.find(panel.pid, translate("Mark all read")),
                                         "Mark all read did not appear")
                    assert accessibility.call(mark_read, "org.a11y.atspi.Component", "GrabFocus")[0]
                    subprocess.run([keyboard, "enter"], check=True)
                    wait_for(lambda: badge_count() == 0 and dismiss_button("Missed before daemon exit"),
                             "marking notifications read did not clear the badge and preserve the row")
                finally:
                    daemon.terminate()
            wait_for(empty_center, "panel did not clear history after daemon exit")
            wait_for(lambda: badge_count() == 0, "the badge stayed visible with empty history")
            assert daemon.returncode == 0 and panel.poll() is None
        finally:
            panel.terminate()
    print(f"{language} {width}×{height}: markup, icons, Info styling, row dismissal, focus and badge updates passed.")


if __name__ == "__main__":
    main()
