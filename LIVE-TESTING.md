# PlainrootDE notification live test plans

Run the commands from the `plainroot-desktop` root. Build once with
`just build`. The nested Wayland tests use a Hyprland host, `grim`, `notify-send`, and the
workspace's virtual pointer fixture. The staged checks use `gdbus` and
`notify-send`. Work in a private session so the host notification server
keeps its own bus name.

## 1. Smoke test the build tree

Exercise the daemon and both CLI clients on a private bus.

```sh
meson test -C build/plainroot-notifications --print-errorlogs
dbus-run-session -- python3 -B plainroot-notifications/tests/protocol.py \
  build/plainroot-notifications/plainroot-notificationsd \
  build/plainroot-notifications/plainroot-notify \
  build/plainroot-cli/plainroot-ctl
```

The protocol fixture checks server information, unique nonzero IDs,
replacement, expiration, explicit close, ignored unknown hints, named and
local image sources, raw image hints, desktop-entry icon fallback and
history metadata, and a second daemon's attempt to
acquire the same name.

Run the actual Just recipes as a separate smoke check. This covers argument
forwarding through the recipes and localization wrapper.

```sh
dbus-run-session -- bash -e <<'SH'
export PLAINROOT_REBUILD=0
./scripts/run-localized.sh en "$PWD/build/plainroot-notifications/po" \
  ./build/plainroot-notifications/plainroot-notificationsd --run --no-display &
daemon=$!
trap 'kill "$daemon" 2>/dev/null || true; wait "$daemon" 2>/dev/null || true' EXIT

owner_ready=false
for attempt in {1..80}; do
  if [[ "$(gdbus call --session --dest org.freedesktop.DBus \
      --object-path /org/freedesktop/DBus \
      --method org.freedesktop.DBus.NameHasOwner org.freedesktop.Notifications)" == "(true,)" ]]; then
    owner_ready=true
    break
  fi
  kill -0 "$daemon"
  sleep 0.05
done
[[ "$owner_ready" == true ]]

just run-notify 'Backup complete' 'Your files are up to date.'
just run-notify --print-id 'Symbols & spaces' 'Literal $(printf changed); café العربية עברית.'
just run-ctl --json notify send 'Another update' 'The title and body both contain spaces.'
SH
```

Expect all three sends to exit successfully. The second command prints a
positive decimal ID. The third emits one JSON object with a positive
`id`. For byte-for-byte verification, start the argument monitor from step 3 on
the same private bus before sending and compare the summary and body arguments with the shell input.

## 2. Verify the popup on Wayland

Run the phone and laptop cases during development. Run the full matrix for
a release. The size overrides give landscape dimensions at scale 1. Test
compositor rotation and non-integer scale separately in the release checks.

```sh
live_notify_test() {
  local language="$1"
  shift
  local state_dir
  state_dir=$(mktemp -d /tmp/plainroot-notifications-live.XXXXXX) || return
  printf 'Logs: %s/plainroot/desktop/debug-session\n' "$state_dir"
  XDG_STATE_HOME="$state_dir" PLAINROOT_DEBUG_SKIP_WALLPAPERD=1 \
    PLAINROOT_DEBUG_EXIT_SESSION_ON_APP_EXIT=1 \
    ./scripts/debug-session.sh "$@" -- \
    python3 -B plainroot-notifications/tests/wayland_live.py build "$language"
}

live_notify_test en --phone
live_notify_test he --phone-size 844x390
live_notify_test ar --tablet
live_notify_test de --tablet-size 1024x768
live_notify_test ru --laptop
```

The fixture checks that the popup paints at the upper trailing edge and
uses the summary as its heading. It compares the native surface heights for
a long body, a summary alone, and a short body while keeping the same
notification ID and Wayland layer. It then fills the stack to verify
newest-first order, overflow hiding and restoration, and per-card dismissal.
It checks the leading icon in LTR and RTL, and verifies replacement and removal
of the icon on the same surface.
It also checks that the daemon advertises body markup and that bold, italic,
and underline change the rendered body without replacing the popup surface.
The body-content fixtures use a local image and a test URI handler to check
inline rendering, replacement, and the exact URI opened on explicit activation.
An independent `notify-send` client checks default, text, and theme icon
actions. The D-Bus monitor verifies the activation token and action signal
reach the same client before the notification closes.
The fixture also replaces a popup positioned by a coordinate pair with one
that has only a single coordinate, verifying it returns to the default stack.
For a placement-only multi-output check, run
`just debug-session --laptop --monitors 2 -- python3 -B plainroot-notifications/tests/wayland_live.py build en --placement-only`.
Look for the success lines in
`consumer.log`. For visual sign-off, check that long mixed-script bodies
wrap and can be scrolled, the summary and close button fit, and Arabic and
Hebrew place the popup at the upper left. In compact and enlarged-text
cases, the dismiss button should stay reachable.

Run the panel history fixture in the same private debug session setup. It
starts the panel before the notification daemon and verifies live insertion,
newest-first order, and exclusion of explicitly dismissed popups. It verifies
that hover pauses the timer and leaving the popup resumes it and retains the
expired snapshot. It also checks icons, body formatting, category-driven Info
colors, pointer and keyboard dismissal, and action delivery from a retained
row. The fixture uses Python GObject bindings to check unread counts, row
focus, and the empty state over the private AT-SPI bus.

```sh
PLAINROOT_REBUILD=0 PLAINROOT_DEBUG_SKIP_WALLPAPERD=1 \
  PLAINROOT_DEBUG_EXIT_SESSION_ON_APP_EXIT=1 just debug-session --phone -- \
  python3 -B plainroot-notifications/tests/panel_history_live.py build en
```

## 3. Verify staged activation and the notification lifecycle

The automated install fixture installs the notification package into a
temporary prefix. It checks the service descriptors and has `notify-send`
activate the installed daemon from a private D-Bus session. The installed
Plainroot client then replaces and closes the same popup. The fixture also
starts a detached daemon with `--run --headless`, verifies that it displays
a notification, and stops it with `--stop`.

```sh
PLAINROOT_REBUILD=0 PLAINROOT_DEBUG_SKIP_WALLPAPERD=1 \
  PLAINROOT_DEBUG_EXIT_SESSION_ON_APP_EXIT=1 just debug-session --laptop -- \
  python3 -B plainroot-notifications/tests/activation_live.py build
```

Run `just stage` to refresh the staged files and open a clean Wayland
session shell.

```sh
PLAINROOT_REBUILD=0 PLAINROOT_STAGE=0 just staged-session
```

Run the following one command at a time inside that shell so you can
see each popup before replacing or closing it. In a fresh staged session
the first call returns `(false,)`. The first send activates the staged daemon, and
the server information identifies PlainrootDE and protocol version 1.3.

```sh
gdbus call --session --dest org.freedesktop.DBus \
  --object-path /org/freedesktop/DBus \
  --method org.freedesktop.DBus.NameHasOwner org.freedesktop.Notifications

id=$(notify-send --print-id --expire-time 0 \
  'Backup complete' 'Your files are up to date.')

gdbus call --session --dest org.freedesktop.Notifications \
  --object-path /org/freedesktop/Notifications \
  --method org.freedesktop.Notifications.GetServerInformation

replacement=$(plainroot-notify --print-id --replace-id "$id" --expire-time 0 \
  'Backup finished' 'The body was replaced in place.')
test "$id" = "$replacement"

plainroot-ctl --json notify close "$id"
```

The popup should update in place and close after the final command. The
close result should contain the original ID and `"closed":true`. Confirm
that the staged shell can start a new daemon by closing the shell and
repeating the activation check in a fresh staged session.

Monitor the lifecycle signals from a staged shell before running a case.

```sh
gdbus monitor --session --dest org.freedesktop.Notifications \
  --object-path /org/freedesktop/Notifications &
signal_monitor=$!
```

For exact argument checks, use this monitor instead.

```sh
dbus-monitor --session --monitor \
  "type='method_call',interface='org.freedesktop.Notifications',member='Notify'" &
argument_monitor=$!
```

| Case | Action | Expected result |
| --- | --- | --- |
| Transient expiration | Send with `notify-send --transient --print-id --expire-time 2000 'Expires'` and wait. | The popup disappears and `NotificationClosed` reports reason 1. |
| Persistent timeout | Send with `plainroot-notify --print-id --expire-time 2000 'Retain in history'`, wait, and recall it by ID. | The popup moves to history on timeout. Recall removes it and reports reason 3. |
| User dismissal | Send with `--expire-time 0` and click the dismiss icon. | The popup disappears and the reason is 2. |
| Client close | Send with `--expire-time 0` and run `plainroot-ctl notify close ID`. | The popup disappears and the reason is 3. |
| Critical urgency | Send with `--urgency critical`, wait at least 10 seconds, then dismiss. | The popup persists until dismissal. |
| Pending notifications | Send two indefinite messages, then dismiss the newer popup. | The newer message appears first and the older active message becomes visible again. |
| Duplicate close | Close an ID twice. | The first close succeeds and the second returns an error. |
| Competing server | Start a second `plainroot-notificationsd --run` on the same private bus. | The second daemon exits with an error and the original daemon still handles the next send. |

Use `kill "$signal_monitor"` or `kill "$argument_monitor"` after the
monitoring checks, then exit the staged shell.

## 4. Verify notification sounds

Run the sound fixture in a private Wayland session with `pulseaudio` and
`pactl`. It starts a separate PulseAudio server with a silent null sink.

```sh
PLAINROOT_REBUILD=0 PLAINROOT_DEBUG_SKIP_WALLPAPERD=1 \
  PLAINROOT_DEBUG_EXIT_SESSION_ON_APP_EXIT=1 just debug-session --phone -- \
  python3 -B plainroot-notifications/tests/sound_live.py build
```

The fixture checks file and named sound playback, fallback, suppression,
and cancellation when a notification closes.

## 5. Release checks

- Send while another application has keyboard focus. Confirm it keeps
  receiving input while the popup is visible. Change the appearance theme
  and confirm that open and subsequent notifications follow it.
- Open a notification in a two-output session and change output scale or
  disconnect the display carrying the popup. Record placement, any
  dismissal signal, daemon health, and whether the next notification
  appears on the remaining output.
- Repeat the basic send, replacement, and dismissal flow on another Wayland
  compositor that supports layer shell. Repeat staged activation after
  ending the first session.
- Repeat the send, replace, and close cycle with mixed scripts and a long
  body. Watch for flicker, CPU activity between events, and growth in
  resident memory across identical cycles.

For each run, record the workspace commit, compositor, output dimensions
and scale, locale, client used, returned ID or signal reason, and pass or
fail. Keep the nested `consumer.log` and `hyprland.log` for failures.
