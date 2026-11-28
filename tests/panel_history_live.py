"""Exercise missed notifications in the panel on a private Wayland session."""

import os
from pathlib import Path
import subprocess
import sys

from protocol import BUS, ICON_COLOR, call, dismiss_history, history, owns_name, wait_for_output, write_icon
from wayland_live import (
    LINK_URI, action_signals, count_pixels, hypr, image_link_point, link_fixture, pixel_center, wait_for,
)

HISTORY_ACTION_COLOR = bytes((25, 154, 220))


def main():
    runtime = os.environ.get("XDG_RUNTIME_DIR")
    assert runtime and runtime == os.environ.get("PLAINROOT_DEBUG_SESSION_RUNTIME_DIR")
    build, language = Path(sys.argv[1]).resolve(), sys.argv[2]
    root = Path(__file__).resolve().parents[2]
    notifications = build / "plainroot-notifications"
    panel_build = build / "plainroot-panel"
    locale = root / "scripts/run-localized.sh"
    consumers_build = Path(os.environ["PLAINROOT_CONSUMERS_BUILD_ROOT"])
    pointer = consumers_build / "plainroot-editor/plainroot-editor-virtual-pointer"
    monitor = hypr("monitors")[0]
    width, height = monitor["width"], monitor["height"]
    rtl = language in ("ar", "he")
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
        return next((entry for entry in hypr("layers")[monitor["name"]]["levels"]["2"]
                     if entry["namespace"] == namespace and entry["h"] > 0), None)

    def popup():
        return layer("org.plainroot.Notifications")

    def menu_geometry():
        left = 0 if rtl else width - menu_width
        return f"{left},240 {menu_width}x{min(height, 540) - 240}"

    def menu_view():
        return subprocess.check_output(["grim", "-g", menu_geometry(), "-"])

    def badge_view():
        left = 0 if rtl else width - 24
        return subprocess.check_output(["grim", "-g", f"{left},0 24x20", "-"])

    def row_color():
        x = 85 if rtl else width - 85
        sample = subprocess.check_output(["grim", "-s", "1", "-t", "ppm", "-g", f"{x},286 1x1", "-"])
        assert sample.startswith(b"P6\n1 1\n255\n"), sample
        return tuple(sample[-3:])

    def click(x, y):
        subprocess.run([pointer, str(x), str(y), str(width), str(height)], check=True)

    def send(timeout, summary, *body, urgency="normal", app_icon="", application=""):
        return int(subprocess.check_output([notifications / "plainroot-notify", "--print-id",
            "--expire-time", str(timeout), "--urgency", urgency, "--icon", app_icon,
            "--app-name", application,
            summary, *body], text=True))

    def expire(summary, *body, urgency="normal", app_icon=""):
        send(800, summary, *body, urgency=urgency, app_icon=app_icon)
        wait_for(popup, f"{summary} did not appear")
        wait_for(lambda: not popup(), f"{summary} did not expire")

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
            empty = wait_for(lambda: (current := menu_view()) != desktop and current,
                             "empty notification tab did not appear")
            badge_empty = badge_view()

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
                    wait_for(lambda: menu_view() == empty and badge_view() == badge_empty,
                             "plain history entry did not clear")
                    markup_id = send(800, "Missed notification", "<b><i><u>Markup history sample</u></i></b>",
                                     app_icon=icon.as_uri(), application="Fixture application")
                    wait_for(lambda: "Markup history sample" in history(), "styled history entry did not expire")
                    styled_view = wait_for(lambda: (current := menu_view()) not in (empty, desktop) and current,
                                           "styled history entry did not render")
                    assert plain_view != styled_view, "markup had no effect in the panel"
                    dismiss_history(markup_id)
                    wait_for(lambda: menu_view() == empty and badge_view() == badge_empty,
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
                    wait_for(lambda: menu_view() == empty and badge_view() == badge_empty,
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
                                    wait_for(lambda: menu_view() == empty and badge_view() == badge_empty,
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
                    badge_one = wait_for(lambda: (current := badge_view()) != badge_empty and current,
                                         "the first notification did not show the count badge")
                    normal_row_color = row_color()
                    wait_for(lambda: count_pixels(menu_geometry(), ICON_COLOR) > 100,
                             "the expired notification lost its icon in the open panel")

                    click(width // 2, height - 4)
                    wait_for(lambda: menu_view() == desktop, "the panel menu did not close")

                    send(1800, "Interacted popup", "This entry should stay out of the panel.")
                    notice = wait_for(popup, "popup for interaction missing")
                    click(notice["x"] + notice["w"] // 2, notice["y"] + 54)
                    wait_for(lambda: not popup(), "interacted popup did not expire")
                    assert "Interacted popup" not in history()

                    dismissed = send(4000, "Dismissed popup")
                    notice = wait_for(popup, "popup for dismissal missing")
                    click(notice["x"] + (36 if rtl else notice["w"] - 36), notice["y"] + 30)
                    wait_for(lambda: not popup(), "dismiss button did not close its popup")
                    assert call("CloseNotification", str(dismissed), check=False).returncode != 0
                    assert "Dismissed popup" not in history()

                    expire("Latest missed notification", urgency="low")
                    stored = history()
                    assert stored.index("Latest missed notification") < stored.index("Missed notification")
                    toggle_menu()
                    wait_for(lambda: menu_view() not in (desktop, empty, first),
                             "reopened tab did not show the latest missed notification")
                    wait_for(lambda: badge_view() not in (badge_empty, badge_one),
                             "the count badge did not update after a second notification")
                    wait_for(lambda: (current := row_color()) != normal_row_color and current[2] > current[0],
                             "the low-urgency row did not take the theme's Info color")
                    wait_for(lambda: count_pixels(menu_geometry(), ICON_COLOR) > 100,
                             "reopening the panel did not restore the notification icon")

                    click(52 if rtl else width - 52, 308)
                    wait_for(lambda: "Latest missed notification" not in history(),
                             "the row's close button did not remove it from daemon history")
                    assert "Missed notification" in history()
                    wait_for(lambda: badge_view() == badge_one,
                             "dismissing one row did not decrease the badge count")
                    subprocess.run([panel_build / "plainroot-panel-virtual-keyboard", "enter"], check=True)
                    wait_for(lambda: "Missed notification" not in history(),
                             "keyboard focus did not move to the next close button after dismissal")
                    wait_for(lambda: menu_view() == empty and badge_view() == badge_empty,
                             "dismissing the last row did not restore the empty tab and badge")

                    expire("Missed before daemon exit")
                    wait_for(lambda: badge_view() == badge_one,
                             "the badge did not return after another expiry")
                finally:
                    daemon.terminate()
            wait_for(lambda: menu_view() == empty, "panel did not clear history after daemon exit")
            wait_for(lambda: badge_view() == badge_empty, "the badge stayed visible with empty history")
            assert daemon.returncode == 0 and panel.poll() is None
        finally:
            panel.terminate()
    print(f"{language} {width}×{height}: markup, icons, Info styling, row dismissal, focus and badge updates passed.")


if __name__ == "__main__":
    main()
