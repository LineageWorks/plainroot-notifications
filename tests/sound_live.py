"""Check notification playback through an isolated PulseAudio null sink."""

from array import array
import math
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import wave

from protocol import call, owns_name, returned_id
from wayland_live import hypr, wait_for


def playback_fixture(path):
    rate = 8000
    samples = array("h", (int(4000 * math.sin(2 * math.pi * 440 * sample / rate))
                          for sample in range(rate * 4)))
    if sys.byteorder != "little":
        samples.byteswap()
    with wave.open(str(path), "wb") as output:
        output.setparams((1, 2, rate, 0, "NONE", ""))
        output.writeframes(samples.tobytes())


def main():
    runtime = os.environ.get("XDG_RUNTIME_DIR")
    assert runtime and runtime == os.environ.get("PLAINROOT_DEBUG_SESSION_RUNTIME_DIR")
    build = Path(sys.argv[1]).resolve()
    daemon = build / "plainroot-notifications/plainroot-notificationsd"

    with tempfile.TemporaryDirectory(prefix="notify-audio.", dir=runtime) as fixture:
        root = Path(fixture)
        data = root / "data"
        theme = data / "sounds/freedesktop"
        output = theme / "stereo"
        output.mkdir(parents=True)
        sound = output / "message-new-instant.wav"
        playback_fixture(sound)
        (theme / "index.theme").write_text(
            "[Sound Theme]\nName=Fixture\nDirectories=stereo\n"
            "[stereo]\nOutputProfile=stereo\n", encoding="utf-8")
        socket = root / "pulse"
        server = f"unix:{socket}"
        env = dict(os.environ, PULSE_SERVER=server, PULSE_RUNTIME_PATH=str(root / "pulse-runtime"),
                   PULSE_STATE_PATH=str(root / "pulse-state"), CANBERRA_DRIVER="pulse",
                   XDG_DATA_HOME=str(data), XDG_DATA_DIRS=str(data), XDG_STATE_HOME=str(root / "state"))
        arguments = [
            "pulseaudio", "--daemonize=no", "--exit-idle-time=-1", "--use-pid-file=no",
            "--disable-shm=yes", "-n", "-L",
            f"module-native-protocol-unix socket={socket} auth-anonymous=1",
            "-L", "module-null-sink sink_name=notification_test",
        ]

        def client(*arguments, check=True):
            return subprocess.run(["pactl", "--server", server, *arguments], text=True,
                                  capture_output=True, check=check)

        def playing():
            return bool(client("list", "short", "sink-inputs").stdout.strip())

        def popup_visible():
            return any(entry["namespace"] == "org.plainroot.Notifications"
                       for output in hypr("layers").values()
                       for entry in output["levels"]["2"])

        with subprocess.Popen(arguments, env=env) as pulse:
            try:
                wait_for(lambda: socket.exists() and client("info", check=False).returncode == 0,
                         "the isolated PulseAudio server did not start")
                client("set-default-sink", "notification_test")
                with subprocess.Popen([daemon, "--run"], env=env) as service:
                    try:
                        wait_for(owns_name, "the notification daemon did not start")
                        assert "'sound'" in call("GetCapabilities").stdout
                        for hints in (
                            f"'sound-file': <'{sound}'>",
                            "'sound-name': <'message-new-instant'>",
                            "'sound-name': <'message-new-instant'>, 'sound-file': <'/missing.wav'>",
                        ):
                            id = returned_id(call(
                                "Notify", "--", "Sound fixture", "0", "", "Sound test", "", "[]",
                                "{" + hints + "}", "0").stdout)
                            wait_for(playing, f"the isolated sink did not play {hints}")
                            call("CloseNotification", str(id))
                            wait_for(lambda: not playing() and not popup_visible(),
                                     "closing a notification did not cancel its sound")

                        id = returned_id(call(
                            "Notify", "--", "Sound fixture", "0", "", "Suppress sound", "", "[]",
                            f"{{'sound-file': <'{sound}'>, 'sound-name': <'message-new-instant'>, "
                            "'suppress-sound': <true>}", "0").stdout)
                        wait_for(popup_visible, "the suppressed notification did not display")
                        time.sleep(0.25)
                        assert not playing(), "suppress-sound did not override the playback hints"
                        call("CloseNotification", str(id))
                    finally:
                        service.terminate()
                assert service.returncode == 0
            finally:
                pulse.terminate()
        print("File and themed notification playback, suppression, and cancellation verified.")


if __name__ == "__main__":
    main()
