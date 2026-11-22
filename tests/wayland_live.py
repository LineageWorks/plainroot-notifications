"""Show, replace and dismiss a popup in a private Plainroot debug session."""

import json
import os
from pathlib import Path
import subprocess
import sys
import time

from protocol import call, owns_name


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


def main():
    runtime = os.environ.get("XDG_RUNTIME_DIR")
    assert runtime and runtime == os.environ.get("PLAINROOT_DEBUG_SESSION_RUNTIME_DIR")
    build = Path(sys.argv[1]).resolve()
    language = sys.argv[2]
    root = Path(__file__).resolve().parents[2]
    notifications = build / "plainroot-notifications"
    locale = root / "scripts/run-localized.sh"
    pointer = build / "plainroot-editor/plainroot-editor-virtual-pointer"
    output = hypr("monitors")[0]
    width, height = output["width"], output["height"]

    def layer():
        levels = hypr("layers")[output["name"]]["levels"]
        return next((entry for entry in levels["2"]
                     if entry["namespace"] == "org.plainroot.Notifications"), None)

    def frame(geometry=None):
        selection = ["-o", output["name"]] if geometry is None else ["-g", geometry]
        return subprocess.check_output(["grim", *selection, "-"])

    def card_color(popup, bottom_inset):
        x = popup["x"] + popup["w"] // 2
        y = popup["y"] + popup["h"] - bottom_inset
        pixel = subprocess.check_output(
            ["grim", "-s", "1", "-t", "ppm", "-g", f"{x},{y} 1x1", "-"])
        assert pixel.startswith(b"P6\n1 1\n255\n"), pixel
        return tuple(pixel[-3:])

    with subprocess.Popen([locale, language, notifications / "po",
                           notifications / "plainroot-notificationsd"]) as daemon:
        try:
            wait_for(owns_name, "daemon did not acquire the session bus")
            assert call("GetCapabilities").stdout.strip() == "(['body'],)"
            before = frame()
            ctl = build / "plainroot-cli/plainroot-ctl"
            notification = json.loads(subprocess.check_output(
                [ctl, "--json", "notify", "send", "--expire-time", "0",
                 "--app-name", "Fixture", "First summary",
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
            first_header = frame(header)
            replace = [notifications / "plainroot-notify", "--replace-id", str(notification),
                       "--print-id", "--expire-time", "0", "--app-name", "Fixture"]
            summary = "Replacement summary"
            assert int(subprocess.check_output([*replace, summary], text=True)) == notification
            wait_for(lambda: frame(header) != first_header,
                     "the heading did not update when the summary changed")
            compact = wait_for(
                lambda: (current := layer()) and header_height <= current["h"] <= 96 and current,
                "the surface did not shrink to the header")
            assert compact["address"] == original["address"], "replacement recreated the layer"

            body = "بعض النصوص • הודעת בדיקה"
            assert int(subprocess.check_output([*replace, summary, body], text=True)) == notification
            short = wait_for(
                lambda: (current := layer()) and compact["h"] < current["h"] < original["h"] and current,
                "the surface did not grow to fit a short body")
            assert short["address"] == original["address"], "restoring the body recreated the layer"

            normal_color = card_color(short, 8)
            colors = {normal_color}
            for urgency in ("critical", "low", "normal"):
                assert int(subprocess.check_output(
                    [*replace, "--urgency", urgency, summary, body], text=True)) == notification
                if urgency == "normal":
                    wait_for(lambda: card_color(short, 8) == normal_color,
                             "normal urgency did not restore the default card color")
                else:
                    color = wait_for(
                        lambda: (current := card_color(short, 8)) not in colors and current,
                        f"{urgency} urgency did not change the card color")
                    assert card_color(short, 36) == color, "body and card backgrounds differ"
                    colors.add(color)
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
        finally:
            daemon.terminate()
    assert daemon.returncode == 0
    print(f"{language} {width}×{height}: popup heights {original['h']} → {compact['h']} → "
          f"{short['h']}, urgency colors verified, same surface and dismissed.")


if __name__ == "__main__":
    main()
