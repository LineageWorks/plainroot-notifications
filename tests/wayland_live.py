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
                 "A test message with a wrapped body. تجربة إشعار. בדיקת התראה."], text=True))["id"]
            original = wait_for(layer, "no notification layer appeared")
            wait_for(lambda: frame() != before, "notification layer did not paint")
            rtl = language in ("ar", "he")
            if rtl:
                assert original["x"] < 32, original
            else:
                assert original["x"] + original["w"] > width - 32, original

            header_height = 68
            header = f'{original["x"]},{original["y"]} {original["w"]}x{header_height}'
            body = (f'{original["x"]},{original["y"] + header_height} '
                    f'{original["w"]}x{original["h"] - header_height}')
            first_header = frame(header)
            first_body = frame(body)
            replace = [notifications / "plainroot-notify", "--replace-id", str(notification),
                       "--print-id", "--expire-time", "0", "--app-name", "Fixture",
                       "Replacement summary"]
            assert int(subprocess.check_output(replace, text=True)) == notification
            wait_for(lambda: frame(header) != first_header,
                     "the heading did not update when the summary changed")
            empty_body = wait_for(lambda: (current := frame(body)) != first_body and current,
                                  "replacing with a summary alone did not clear the body")
            assert layer()["address"] == original["address"], "replacement recreated the layer"

            assert int(subprocess.check_output([*replace, "بعض النصوص • הודעת בדיקה"],
                                               text=True)) == notification
            wait_for(lambda: frame(body) != empty_body, "replacement did not restore the body")
            assert layer()["address"] == original["address"], "restoring the body recreated the layer"

            x = original["x"] + (36 if rtl else original["w"] - 36)
            y = original["y"] + 30
            subprocess.run([pointer, str(x), str(y), str(width), str(height)], check=True)
            wait_for(lambda: not layer(), "dismiss button did not close the notification")
        finally:
            daemon.terminate()
    assert daemon.returncode == 0
    print(f"{language} {width}×{height}: notifications displayed, replaced in place and dismissed.")


if __name__ == "__main__":
    main()
