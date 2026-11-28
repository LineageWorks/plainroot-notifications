"""Exercise notification popups in a private Plainroot debug session."""

import json
from ast import literal_eval
from math import prod
import os
from pathlib import Path
import re
import subprocess
import sys
import time

from protocol import BUS, ICON_COLOR, call, owns_name, returned_id, wait_for_output, write_icon

BODY_IMAGE_COLOR = bytes((12, 231, 122))
ACTION_ICON_COLOR = bytes((170, 42, 235))
LINK_URI = "https://example.test/notice?a=1&b=2"


def link_fixture(runtime, suffix):
    image = Path(runtime) / f"notification body {suffix}.svg"
    write_icon(image, BODY_IMAGE_COLOR)
    target = Path(runtime) / f"notification-link-{suffix}.log"
    target.write_text("", encoding="utf-8")
    opener = Path(runtime) / f"notification-opener-{suffix}"
    opener.write_text(
        "#!/bin/sh\nprintf '%s\\n' \"$1\" >> \"$PLAINROOT_TEST_LINK_LOG\"\n", encoding="utf-8")
    opener.chmod(0o700)
    env = dict(os.environ, PLAINROOT_HOST_URI_OPENER=str(opener),
               PLAINROOT_TEST_LINK_LOG=str(target))
    markup = (f'<a href="{LINK_URI.replace("&", "&amp;")}"><b>Open</b> document</a>\n'
              f'<img src="{image.as_uri()}" alt="Fixture image"/>')
    return markup, target, env


def hypr(command):
    return json.loads(subprocess.check_output(["hyprctl", "-j", command], text=True))


def wait_for(predicate, failure):
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        result = predicate()
        if result:
            return result
        time.sleep(0.05)
    raise AssertionError(failure)


def pixels(geometry):
    ppm = subprocess.check_output(["grim", "-s", "1", "-t", "ppm", "-g", geometry, "-"])
    magic, size, depth, rgb = ppm.split(b"\n", 3)
    width, height = map(int, size.split())
    assert magic == b"P6" and depth == b"255" and len(rgb) == 3 * prod((width, height)), ppm[:30]
    return width, rgb


def count_pixels(geometry, color):
    _, rgb = pixels(geometry)
    return sum(rgb[i:i + 3] == color for i in range(0, len(rgb), 3))


def pixel_center(geometry, match):
    width, rgb = pixels(geometry)
    matches = [index // 3 for index in range(0, len(rgb), 3) if match(rgb[index:index + 3])]
    if len(matches) < 50:
        return None
    x, y = map(int, geometry.split()[0].split(","))
    return x + sum(index % width for index in matches) // len(matches), \
        y + sum(index // width for index in matches) // len(matches)


def image_link_point(geometry):
    # The fixture image starts on the line below the link, at the same
    # leading edge. Find its actual origin after compositor transitions.
    width, rgb = pixels(geometry)
    matching = [i // 3 for i in range(0, len(rgb), 3) if rgb[i:i + 3] == BODY_IMAGE_COLOR]
    if len(matching) < 100:
        return None
    origin_x, origin_y = map(int, geometry.split()[0].split(","))
    return origin_x + matching[0] % width + 12, origin_y + matching[0] // width - 10


def action_signals(monitor_output, notification_id, key, resident=False):
    signals = {}
    for signal in monitor_output.split("signal "):
        if f"uint32 {notification_id}\n" not in signal:
            continue
        match = re.search(r"destination=([^ ]+).*; member=(\w+)", signal)
        if match:
            signals[match[2]] = (match[1], signal)
    expected = ["ActivationToken", "ActionInvoked"]
    if not resident:
        expected.append("NotificationClosed")
    assert list(signals) == expected, signals
    token_destination, token_signal = signals["ActivationToken"]
    action_destination, action_signal = signals["ActionInvoked"]
    assert token_destination == action_destination and action_destination.startswith(":"), signals
    assert re.search(r'string "[^"]+"', token_signal), token_signal
    assert f'string "{key}"' in action_signal, action_signal
    if not resident:
        assert signals["NotificationClosed"][1].endswith("uint32 2\n"), signals


def main():
    runtime = os.environ.get("XDG_RUNTIME_DIR")
    assert runtime and runtime == os.environ.get("PLAINROOT_DEBUG_SESSION_RUNTIME_DIR")
    build = Path(sys.argv[1]).resolve()
    language = sys.argv[2]
    root = Path(__file__).resolve().parents[2]
    notifications = build / "plainroot-notifications"
    locale = root / "scripts/run-localized.sh"
    consumers_build = Path(os.environ["PLAINROOT_CONSUMERS_BUILD_ROOT"])
    pointer = consumers_build / "plainroot-editor/plainroot-editor-virtual-pointer"
    outputs = hypr("monitors")
    output = outputs[0]
    width, height = output["width"], output["height"]
    icon = Path(runtime) / "notification test.svg"
    replacement_icon = Path(runtime) / "notification replacement.svg"
    replacement_color = bytes((10, 172, 228))
    write_icon(icon)
    write_icon(replacement_icon, replacement_color)
    rich_body, link_log, daemon_env = link_fixture(runtime, "popup")
    daemon_env["XDG_STATE_HOME"] = str(Path(runtime) / "notification-popup-state")
    icon_theme = Path(runtime) / "notification-action-icons"
    actions_dir = icon_theme / "icons/hicolor/24x24/actions"
    actions_dir.mkdir(parents=True, exist_ok=True)
    (actions_dir.parent.parent / "index.theme").write_text(
        "[Icon Theme]\nName=Fixture\nDirectories=24x24/actions\n"
        "[24x24/actions]\nSize=24\nType=Fixed\n", encoding="utf-8")
    action_key = "plainroot-test-notification-action"
    write_icon(actions_dir / f"{action_key}.svg", ACTION_ICON_COLOR)
    daemon_env["XDG_DATA_DIRS"] = str(icon_theme) + ":" + os.environ.get(
        "XDG_DATA_DIRS", "/usr/local/share:/usr/share")
    subprocess.run(["hyprctl", "dismissnotify"], check=True, stdout=subprocess.DEVNULL)

    def layers(monitor=output):
        levels = hypr("layers")[monitor["name"]]["levels"]
        return sorted((entry for entry in levels["2"]
                       if entry["namespace"] == "org.plainroot.Notifications"),
                      key=lambda entry: entry["y"])

    def layer():
        return next(iter(layers()), None)

    def frame(geometry=None):
        selection = ["-o", output["name"]] if geometry is None else ["-g", geometry]
        return subprocess.check_output(["grim", *selection, "-"])

    def settled_frame(geometry):
        previous = None
        stable = 0

        def snapshot():
            nonlocal previous, stable
            image = frame(geometry)
            stable = stable + 1 if image == previous else 0
            previous = image
            return image if stable >= 3 else None

        return wait_for(snapshot, "the popup did not settle")

    def card_color(popup, bottom_inset):
        x = popup["x"] + popup["w"] // 2
        y = popup["y"] + popup["h"] - bottom_inset
        pixel = subprocess.check_output(
            ["grim", "-s", "1", "-t", "ppm", "-g", f"{x},{y} 1x1", "-"])
        assert pixel.startswith(b"P6\n1 1\n255\n"), pixel
        return tuple(pixel[-3:])

    def addresses(stack):
        return [item["address"] for item in stack]

    def add_to_stack(previous, count, popup_height):
        stack = layers()
        if len(stack) != count or not all(item["h"] == popup_height for item in stack):
            return None
        if stack[0]["address"] in addresses(previous):
            return None
        if addresses(stack[1:]) != addresses(previous[:count - 1]):
            return None
        return stack

    def forms_column(stack, gap):
        return stack[-1]["y"] + stack[-1]["h"] <= height and all(
            newer["x"] == older["x"] and newer["w"] == older["w"]
            and newer["y"] + newer["h"] + gap == older["y"]
            for newer, older in zip(stack, stack[1:]))

    def check_placement():
        x, y = output["x"] + width // 2, output["y"] + height // 2
        positioned = returned_id(call(
            "Notify", "--", "Fixture", "0", "", "Position fixture", "", "[]",
            f"{{'x': <{x}>, 'y': <{y}>}}", "0").stdout)
        positioned_card = wait_for(
            lambda: (current := layer()) and abs(current["y"] - y) < 80 and current,
            "paired coordinates did not place the popup near the requested point")
        assert abs(positioned_card["x"] + positioned_card["w"] // 2 - x) < 8, positioned_card
        assert returned_id(call(
            "Notify", "--", "Fixture", str(positioned), "", "Position fixture", "", "[]",
            f"{{'x': <{x}>}}", "0").stdout) == positioned
        default_card = wait_for(lambda: (current := layer()) and current["y"] - output["y"] < 60
                                and current, "a lone coordinate did not restore normal placement")
        assert default_card["address"] == positioned_card["address"]
        call("CloseNotification", str(positioned))
        wait_for(lambda: not layer(), "positioned popup did not close")

        if len(outputs) > 1:
            secondary = outputs[1]
            x = secondary["x"] + int(secondary["width"] / secondary["scale"] / 2)
            y = secondary["y"] + int(secondary["height"] / secondary["scale"] / 2)
            positioned = returned_id(call(
                "Notify", "--", "Fixture", "0", "", "Secondary output", "", "[]",
                f"{{'x': <{x}>, 'y': <{y}>}}", "0").stdout)
            wait_for(lambda: layers(secondary), "coordinates did not select the second output")
            assert not layer(), "positioned notification also appeared on the first output"
            call("CloseNotification", str(positioned))
            wait_for(lambda: not layers(secondary), "popup on the second output did not close")
        print(f"Coordinate hint placement verified with {len(outputs)} output(s).")

    with subprocess.Popen([locale, language, notifications / "po",
                           notifications / "plainroot-notificationsd", "--run"], env=daemon_env) as daemon:
        try:
            wait_for(owns_name, "daemon did not acquire the session bus")
            capabilities, = literal_eval(call("GetCapabilities").stdout.strip())
            assert set(capabilities) - {"sound"} == {
                "body", "icon-static", "body-markup", "body-hyperlinks", "body-images",
                "actions", "action-icons", "persistence",
            }, capabilities
            if sys.argv[3:] == ["--placement-only"]:
                assert len(outputs) >= 2, "request a debug session with at least two outputs"
                check_placement()
                return
            before = frame()
            ctl = build / "plainroot-cli/plainroot-ctl"
            notification = json.loads(subprocess.check_output(
                [ctl, "--json", "notify", "send", "--expire-time", "0",
                 "--app-name", "Fixture", "--icon", str(icon), "First summary",
                 "A test message with a wrapped body. تجربة إشعار. בדיקת התראה. " * 20],
                text=True))["id"]
            original = wait_for(layer, "no notification layer appeared")
            wait_for(lambda: frame() != before, "notification layer did not paint")
            rtl = language in ("ar", "he")
            if rtl:
                assert original["x"] < 32, original
            else:
                assert original["x"] + original["w"] > width - 32, original

            header_height = 68
            header = f'{original["x"]},{original["y"]} {original["w"]}x{header_height}'
            start_x = original["x"] + (original["w"] - 68 if rtl else 0)
            leading = f'{start_x},{original["y"]} 68x{header_height}'
            wait_for(lambda: count_pixels(leading, ICON_COLOR) > 100,
                     "the supplied icon did not render at the leading edge")
            first_header = frame(header)
            replace = [notifications / "plainroot-notify", "--replace-id", str(notification),
                       "--print-id", "--expire-time", "0", "--app-name", "Fixture"]
            summary = "Replacement summary"
            assert int(subprocess.check_output(
                [*replace, "--icon", replacement_icon.as_uri(), summary], text=True)) == notification
            wait_for(lambda: count_pixels(leading, replacement_color) > 100,
                     "replacing the notification did not replace its icon")
            assert layer()["address"] == original["address"]
            assert int(subprocess.check_output([*replace, summary], text=True)) == notification
            wait_for(lambda: frame(header) != first_header,
                     "the heading did not update when the summary changed")
            compact = wait_for(
                lambda: (current := layer()) and header_height <= current["h"] <= 96 and current,
                "the surface did not shrink to the header")
            assert compact["address"] == original["address"], "replacement recreated the layer"
            wait_for(lambda: count_pixels(leading, replacement_color) == 0,
                     "an icon-free replacement kept the old icon")

            body = "بعض النصوص • הודעת בדיקה"
            assert int(subprocess.check_output([*replace, summary, body], text=True)) == notification
            short = wait_for(
                lambda: (current := layer()) and compact["h"] < current["h"] < original["h"] and current,
                "the surface did not grow to fit a short body")
            assert short["address"] == original["address"], "restoring the body recreated the layer"

            sample = "Markup sample"
            bounds = f'{short["x"] + 20},{short["y"] + 62} {short["w"] - 40}x30'
            mixed_frame = settled_frame(bounds)
            assert int(subprocess.check_output([*replace, summary, sample], text=True)) == notification
            wait_for(lambda: frame(bounds) != mixed_frame, "the plain markup sample did not paint")
            plain_sample = settled_frame(bounds)
            for tag in ("b", "i", "u"):
                assert int(subprocess.check_output(
                    [*replace, summary, f"<{tag}>{sample}</{tag}>"], text=True)) == notification
                wait_for(lambda: frame(bounds) != plain_sample, f"<{tag}> did not style the body")
                assert int(subprocess.check_output([*replace, summary, sample], text=True)) == notification
                wait_for(lambda: frame(bounds) == plain_sample, f"<{tag}> styling survived replacement")
                assert layer()["address"] == original["address"], "markup replaced the popup surface"
            assert int(subprocess.check_output([*replace, summary, body], text=True)) == notification
            wait_for(lambda: frame(bounds) == mixed_frame, "restoring mixed-script content did not paint")

            normal_color = card_color(short, 8)
            colors = {"normal": normal_color}
            for urgency in ("critical", "low", "normal"):
                assert int(subprocess.check_output(
                    [*replace, "--urgency", urgency, summary, body], text=True)) == notification
                if urgency == "normal":
                    wait_for(lambda: card_color(short, 8) == normal_color,
                             "normal urgency did not restore the default card color")
                else:
                    color = wait_for(
                        lambda: (current := card_color(short, 8)) not in colors.values() and current,
                        f"{urgency} urgency did not change the card color")
                    assert card_color(short, 36) == color, "body and card backgrounds differ"
                    colors[urgency] = color
                assert layer()["address"] == original["address"], "changing urgency recreated the layer"

            x = short["x"] + (36 if rtl else short["w"] - 36)
            y = short["y"] + 30
            subprocess.run([pointer, str(x), str(y), str(width), str(height)], check=True)
            wait_for(lambda: not layer(), "dismiss button did not close the notification")

            standalone = int(subprocess.check_output(
                [notifications / "plainroot-notify", "--print-id", "--expire-time", "0",
                 "Summary only"], text=True))
            wait_for(lambda: (current := layer()) and current["h"] == compact["h"],
                     "a fresh summary-only notification opened at the wrong height")
            call("CloseNotification", str(standalone))
            wait_for(lambda: not layer(), "client close did not remove the summary-only popup")

            notify = [notifications / "plainroot-notify", "--print-id", "--expire-time", "0"]
            body_id = int(subprocess.check_output([*notify, "Linked body", rich_body], text=True))
            rich_popup = wait_for(layer, "notification with an inline image did not appear")
            rich_geometry = f'{rich_popup["x"]},{rich_popup["y"]} {rich_popup["w"]}x{rich_popup["h"]}'
            wait_for(lambda: count_pixels(rich_geometry, BODY_IMAGE_COLOR) > 100,
                     "the local image did not render inside the popup body")
            assert link_log.read_text() == "", "the link opened before the user activated it"
            x, y = wait_for(lambda: image_link_point(rich_geometry), "could not locate the popup link")
            subprocess.run([pointer, str(x), str(y), str(width), str(height)], check=True)
            wait_for(lambda: link_log.read_text().splitlines() == [LINK_URI],
                     "the popup did not open the exact link on click")
            assert int(subprocess.check_output(
                [*notify, "--replace-id", str(body_id), "Replacement body", "No inline image"],
                text=True)) == body_id
            wait_for(lambda: count_pixels(rich_geometry, BODY_IMAGE_COLOR) == 0,
                     "replacing the body did not remove its image")
            call("CloseNotification", str(body_id))
            wait_for(lambda: not layer(), "replaced rich popup did not close")

            for key, action, hints, resident in (
                ("default", "default=Open", (), False),
                ("open", "open=Open the file", (), False),
                (action_key, f"{action_key}=Open", ("--hint=boolean:action-icons:true",), False),
                ("default", "default=Keep", ("--hint=boolean:resident:true",), True),
            ):
                with (subprocess.Popen(
                        ["dbus-monitor", "--session", "--monitor", f"type='signal',interface='{BUS}'"],
                        stdout=subprocess.PIPE,
                    ) as wire):
                    try:
                        wait_for_output(wire, "member=NameAcquired")
                        send = ([notifications / "plainroot-notification-action-fixture", "resident"]
                                if resident else ["notify-send", "--print-id", "--expire-time=0",
                                f"--action={action}", *hints, "Action fixture"])
                        with subprocess.Popen(send, stdout=subprocess.PIPE, text=True) as sender:
                            try:
                                popup = wait_for(layer, "action notification did not appear")
                                geometry = f'{popup["x"]},{popup["y"]} {popup["w"]}x{popup["h"]}'
                                if key == action_key:
                                    x, y = wait_for(lambda: pixel_center(
                                        geometry, lambda rgb: rgb == ACTION_ICON_COLOR),
                                                    "named action icon did not render")
                                elif key == "default":
                                    wait_for(lambda: card_color(popup, 8) == normal_color,
                                             "action card did not paint")
                                    x = popup["x"] + (popup["w"] - 72 if rtl else 72)
                                    y = popup["y"] + 30
                                else:
                                    row_width = min(140, popup["w"] - 44)
                                    row_start = popup["w"] - row_width - 22 if rtl else 22
                                    row = (f'{popup["x"] + row_start},{popup["y"] + popup["h"] - 50} '
                                           f'{row_width}x28')
                                    x, y = wait_for(lambda: (
                                        card_color(popup, 8) == normal_color and pixel_center(
                                            row, lambda rgb: any(abs(a - b) > 60
                                                                for a, b in zip(rgb, normal_color)))),
                                        "text action label did not paint")
                                subprocess.run([pointer, str(x), str(y), str(width), str(height)],
                                               check=True)
                                response, _ = sender.communicate(timeout=5)
                                id_text, selected_key = response.splitlines()
                                assert selected_key == key and sender.returncode == 0, response
                                if resident:
                                    time.sleep(1.6)
                                    assert layer() and layer()["address"] == popup["address"], (
                                        "resident action or original timeout closed the popup")
                                else:
                                    wait_for(lambda: not layer(),
                                             "invoking the action did not close the popup")
                            finally:
                                if sender.poll() is None:
                                    sender.terminate()
                    finally:
                        wire.terminate()
                    wire_output, _ = wire.communicate(timeout=4)
                    action_signals(wire_output.decode(), int(id_text), key, resident)
                    if resident:
                        call("CloseNotification", id_text)
                        wait_for(lambda: not layer(), "closing the resident action popup failed")

            check_placement()

            stack_body = body if height < 450 else "Long body for the notification stack. " * 40
            popup_height = short["h"] if height < 450 else original["h"]
            oldest = int(subprocess.check_output(
                [*notify, "--urgency", "critical", "Oldest notification", stack_body], text=True))
            stack = wait_for(lambda: add_to_stack([], 1, popup_height), "first stack entry missing")
            oldest_address = stack[0]["address"]
            oldest_color = colors["critical"]
            wait_for(lambda: card_color(stack[0], 8) == oldest_color,
                     "oldest stack entry did not paint its critical color")
            newest = int(subprocess.check_output([*notify, "Stack entry 2", stack_body], text=True))
            stack = wait_for(lambda: add_to_stack(stack, 2, popup_height), "second entry did not stack")
            gap = stack[1]["y"] - stack[0]["y"] - popup_height
            assert gap > 0, stack
            top = stack[0]["y"]
            bottom_clearance = 48
            capacity = (height - top - bottom_clearance + gap) // (popup_height + gap)
            assert capacity >= 2, capacity
            for index in range(3, capacity + 2):
                newest = int(subprocess.check_output(
                    [*notify, f"Stack entry {index}", stack_body], text=True))
                stack = wait_for(
                    lambda: (current := add_to_stack(stack, min(index, capacity), popup_height))
                    and current[0]["y"] == top and forms_column(current, gap) and current,
                    f"stack entry {index} did not move earlier cards down")
            assert oldest_address not in addresses(stack), "oldest popup did not hide"

            newest_replace = [*notify, "--replace-id", str(newest), "Shorter top entry"]
            assert int(subprocess.check_output(newest_replace, text=True)) == newest
            wait_for(
                lambda: (current := layers()) and addresses(current[:capacity]) == addresses(stack)
                and current[0]["h"] == compact["h"]
                and forms_column(current, gap) and current,
                "shrinking the top entry did not reflow the stack in place")

            call("CloseNotification", str(newest))
            restored = wait_for(
                lambda: (current := layers()) and len(current) == capacity
                and addresses(current[:-1]) == addresses(stack[1:])
                and current[0]["y"] == top and current[-1]["h"] == popup_height
                and forms_column(current, gap)
                and card_color(current[-1], 8) == oldest_color and current,
                "oldest popup did not return after closing the newest")
            x = restored[-1]["x"] + (36 if rtl else restored[-1]["w"] - 36)
            y = restored[-1]["y"] + 30
            subprocess.run([pointer, str(x), str(y), str(width), str(height)], check=True)
            wait_for(lambda: addresses(layers()) == addresses(restored[:-1]),
                     "dismissing the oldest popup affected other notifications")
            assert call("CloseNotification", str(oldest), check=False).returncode != 0
        finally:
            daemon.terminate()
    assert daemon.returncode == 0
    print(f"{language} {width}×{height}: popup heights {original['h']} → {compact['h']} → "
          f"{short['h']}, markup and urgency colors verified, same surface and dismissed.")
    print(f"Notification column fits {capacity} cards and restores the oldest hidden card.")


if __name__ == "__main__":
    main()
