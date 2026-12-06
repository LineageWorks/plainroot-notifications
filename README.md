# PlainrootDE notifications

`plainroot-notificationsd` implements the
[freedesktop Desktop Notifications 1.3 D-Bus protocol](https://specifications.freedesktop.org/notification/latest/protocol.html).
Run it in a Wayland session with layer-shell support, or let the installed
session-bus activation file start it. It acquires the standard service name
only when the name is available.

```sh
plainroot-notificationsd --run
plainroot-notificationsd --run --headless
plainroot-notificationsd --run --no-display
plainroot-notificationsd --status
plainroot-notificationsd --stop
```

`--run` runs in the foreground. `--run --headless` starts the Wayland daemon
in the background and writes logs to `$XDG_RUNTIME_DIR/plainroot-notificationsd.log`.
`--run --no-display` serves D-Bus in the foreground without a display
and times expiration from receipt. The control commands use the current
session bus without triggering activation. `--status` returns 0 when
Plainroot Notifications is running and 3 when it is stopped. `--stop`
waits for the instance to disconnect from D-Bus and succeeds if it is already stopped.

Popups show the summary, optional application and body, and the local
receipt time. They follow the active theme. Standard system events such as
a connected network, an added device, and a completed transfer use the
informational palette. Critical notifications use the error palette and
stay visible until dismissed, invoked, or closed by the sender. Transport
urgency and semantic styling remain separate.

The stack opens at the upper logical end and leaves room for the panel and
lower edge. Narrow outputs use banners with two visible entries. Tablet
and desktop outputs show up to three, and large outputs up to four,
subject to the available height. Eligible overflow remains accessible
from Control Center. Replacing a live notification preserves its ID and
place in the stack. Unknown replacement IDs return a D-Bus error.

Default presentation time is three seconds for low urgency, five for
normal urgency, and six for informational entries. Pointer interaction
pauses the countdown. A zero timeout keeps the popup open. A positive
timeout expires the live notification and emits the protocol closure once.
The retained snapshot has no executable actions. With the server default
and persistence available, the popup can hide while the notification
remains live and its sender can still replace or recall it.

Control Center combines live non-transient notifications with retained
snapshots. Marking entries read leaves them in the list. Bulk clearing
keeps critical notifications. Transient notifications bypass retained
history. The database is stored under `$XDG_STATE_HOME/plainroot/notifications/`,
with `~/.local/state` as the fallback.

Popups show the supplied icon when it can be resolved and otherwise use a
theme-tinted symbolic icon from Plainroot Art. The notification list also
shows supplied application artwork. Use a local file URI, an absolute file path, or a PNG or SVG icon
name from Adwaita, hicolor, or the XDG icon directories. The daemon also
accepts static images through the freedesktop `image-data` and `image-path`
hints.

Actions appear as buttons below the body. A `default` action makes the
heading activatable. With the `action-icons` hint, a named theme icon can
replace a button's visible label while retaining the label for accessibility.
The daemon sends `ActionInvoked` to the sender's D-Bus connection. It closes
the popup after invocation unless the notification is resident. On a
compositor that provides activation tokens, `ActivationToken` arrives
before `ActionInvoked`. For example,
`notify-send --action='open=Open' 'Backup complete'` waits for the choice.
Control Center offers these actions only for live entries with a connected sender.

The body supports bold, italic, underline, links, and local inline images using the XML-based
[notification markup subset](https://specifications.freedesktop.org/notification/latest/markup.html).
The Wayland daemon advertises `body-markup`, `body-hyperlinks`, and
`body-images`. The summary is plain text. A link opens its desktop handler
on click or keyboard activation. Supported destinations include HTTP, HTTPS,
FTP, mailto, and local directory file URIs. Staged web links use the existing
host URI opener.

Each body can show up to four local PNG, JPEG, GIF, WebP, or SVG images with
a maximum displayed size of 200 × 100 logical units per image. Image
alternative text appears when the file is unavailable. Malformed markup
falls back to literal text. Popup and panel history share the libxml2
parser with external-resource loading disabled.

## Send and close notifications

```sh
plainroot-notify 'Backup complete' 'Your files are up to date.'
plainroot-notify --icon dialog-information 'Backup complete'
plainroot-notify --app-name 'Backup Service' --desktop-entry org.example.Backup 'Backup complete'
plainroot-notify 'Backup complete' '<b>32 files</b> copied to <i>Archive</i>.'
plainroot-notify 'Documentation' '<a href="https://example.org/">Open the manual</a>'
id=$(plainroot-notify --print-id --expire-time 0 'Backup in progress')
plainroot-notify --replace-id "$id" --expire-time 5000 'Backup finished'
plainroot-notify --close "$id"

plainroot-ctl notify send 'Backup complete'
plainroot-ctl --json notify send --urgency low 'Update available'
plainroot-ctl notify close 42
```

Both commands use the versioned `plainroot-notifications` client library and
can send to any freedesktop notification server on the current session bus.
The packaged notification daemon comes with a D-Bus activation descriptor
and a systemd user unit. Private staged sessions use the staged daemon for
D-Bus activation when it is present.

## Sender metadata and placement

When supplied, `app_name` appears below the summary in popups and history.
Both Plainroot CLI commands accept `--app-name` and `--desktop-entry`.
The daemon uses the desktop file's `Icon=` only after trying the explicit
image and icon sources. The history API preserves the sender name, desktop
ID, and category as application-supplied metadata.

A pair of `x` and `y` hints can place a popup near a point in the desktop's
logical coordinate space. The daemon uses the output containing that point,
keeps the popup within its bounds, and uses the normal stack when the
requested position is occupied. A lone coordinate leaves placement unchanged.
[Standard notification hints](https://specifications.freedesktop.org/notification/latest/hints.html)

## Sound

The daemon advertises `sound` when it opens the desktop audio backend.
`sound-file` plays an absolute local file. `sound-name` looks up an event
in the desktop sound theme, including as a fallback if the file is unavailable.
`suppress-sound` takes precedence over both. Closing, replacing, or timing out
a popup cancels its current sound.

## Workspace development

See the [freedesktop coverage plan](SPEC-COVERAGE.md) for the remaining
protocol and capability milestones.

Build and stage with the desktop workspace. Use `just run-notificationsd --run`
and `just run-notify` for build-tree binaries. To test against a private
nested compositor, run the live fixture from the desktop root.

```sh
PLAINROOT_REBUILD=0 PLAINROOT_DEBUG_EXIT_SESSION_ON_APP_EXIT=1 \
  just debug-session --phone -- python3 -B plainroot-notifications/tests/wayland_live.py build en
```

The Meson suite exercises the freedesktop service on a private D-Bus
session without a display. See the [live test plans](LIVE-TESTING.md) for the
Wayland profile matrix, CLI regression, and staged activation checks.
