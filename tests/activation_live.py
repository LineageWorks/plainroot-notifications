"""Check installed D-Bus activation in a private Wayland session."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile

from protocol import CONTROL, call, owns_name, returned_id
from wayland_live import hypr, wait_for


def check_install(prefix):
    daemon = prefix / "bin/plainroot-notificationsd"
    notifier = prefix / "bin/plainroot-notify"

    def popup():
        return next((entry for output in hypr("layers").values() for entry in output["levels"]["2"]
                     if entry["namespace"] == "org.plainroot.Notifications"), None)

    assert not owns_name(), "the daemon started before a notification requested activation"
    assert subprocess.run([daemon, "--status"], timeout=4).returncode == 3
    subprocess.run([daemon, "--stop"], check=True, timeout=4)
    assert not owns_name(), "daemon control activated the notification service"
    id = int(subprocess.check_output(
        ["notify-send", "--print-id", "--expire-time", "0", "D-Bus activation fixture"], text=True))
    assert id > 0 and owns_name()
    info = call("GetServerInformation").stdout
    assert "PlainrootDE Notifications" in info and "'1.3'" in info, info
    original = wait_for(popup, "the activated daemon did not display the first notification")
    updated = int(subprocess.check_output(
        [notifier, "--print-id", "--expire-time", "0", "--replace-id", str(id),
         "Replacement fixture", "Replaced through the installed client."], text=True))
    assert updated == id
    wait_for(lambda: (current := popup()) and current["h"] > original["h"],
             "the installed daemon did not render the replacement")
    assert popup()["address"] == original["address"], "replacement recreated the popup"
    subprocess.run([notifier, "--close", str(id)], check=True)
    wait_for(lambda: not popup(), "the installed client did not close the popup")
    subprocess.run([daemon, "--status"], check=True, timeout=4)
    subprocess.run([daemon, "--stop"], check=True, timeout=8)
    assert not owns_name(), "the installed daemon kept its D-Bus name after stopping"
    print("Installed D-Bus activation, client interoperability, and replacement verified.")

    try:
        subprocess.run([daemon, "--run", "--headless"], check=True, capture_output=True, timeout=12)
        subprocess.run([daemon, "--status"], check=True, timeout=4)
        owner_pid = returned_id(subprocess.check_output(
            ["gdbus", "call", "--session", "--dest", "org.freedesktop.DBus",
             "--object-path", "/org/freedesktop/DBus", "--method",
             "org.freedesktop.DBus.GetConnectionUnixProcessID", CONTROL], text=True))
        assert os.getsid(owner_pid) == owner_pid, "the background process shares the launcher's session"
        assert int(subprocess.check_output(
            [notifier, "--print-id", "--expire-time", "0", "Detached fixture"], text=True)) > 0
        wait_for(popup, "the background daemon did not display a notification")
    finally:
        subprocess.run([daemon, "--stop"], check=True, timeout=8)
    assert not owns_name()
    wait_for(lambda: not popup(), "the background daemon left a popup open")
    print("Detached startup, Wayland popups, and shutdown verified.")


def main():
    runtime = os.environ.get("XDG_RUNTIME_DIR")
    assert runtime and runtime == os.environ.get("PLAINROOT_DEBUG_SESSION_RUNTIME_DIR")
    build = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory(prefix="plainroot-notifications-install.") as workspace:
        scratch = Path(workspace)
        subprocess.run(["meson", "install", "-C", build / "plainroot-notifications", "--no-rebuild",
                        "--destdir", scratch], check=True, stdout=subprocess.DEVNULL)
        prefix = scratch / "usr"
        service = prefix / "share/dbus-1/services/org.freedesktop.Notifications.service"
        assert service.is_file()
        descriptor = service.read_text(encoding="utf-8")
        install_path = '/usr/bin/plainroot-notificationsd'
        assert f'Exec="{install_path}" --run' in descriptor, descriptor
        unit = (prefix / "share/systemd/user/plainroot-notificationsd.service").read_text(encoding="utf-8")
        assert f'ExecStart="{install_path}" --run' in unit, unit
        data_home = scratch / "data"
        services = data_home / "dbus-1/services"
        services.mkdir(parents=True)
        (services / service.name).write_text(descriptor.replace(f'Exec="{install_path}"',
            f'Exec="{prefix / "bin/plainroot-notificationsd"}"'), encoding="utf-8")
        lib_dir = next(prefix.rglob("libplainroot-notifications.so.0")).parent
        sdk_libraries = os.environ.get("LD_LIBRARY_PATH", "")
        library_dirs = [str(lib_dir), *filter(None, sdk_libraries.split(":")),
                        *map(str, sorted(build.glob("plainroot-*")))]
        # Keep driver manifests and other system data visible to the installed daemon.
        data_dirs = os.environ.get("XDG_DATA_DIRS", "/usr/local/share:/usr/share")
        env = dict(os.environ, XDG_DATA_HOME=str(data_home),
                   XDG_DATA_DIRS=f"{prefix / 'share'}:{data_dirs}",
                   XDG_STATE_HOME=str(scratch / "state"), LD_LIBRARY_PATH=":".join(library_dirs))
        subprocess.run(["dbus-run-session", "--", sys.executable, "-B", __file__,
                        "--installed", prefix], env=env, check=True)


if __name__ == "__main__":
    if sys.argv[1] == "--installed":
        check_install(Path(sys.argv[2]))
    else:
        main()
