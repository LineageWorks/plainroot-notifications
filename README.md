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

The daemon uses the required summary as the heading of a themed popup at
the upper trailing edge of the first output. An optional body appears below
the heading. The popup grows with the body up to a scrollable height
limit. Critical notifications use the active theme's error colors and
low-urgency notifications use its info colors. Popups form one column with
the newest at the top. The stack budgets for the desktop panel and a bottom
margin. Older entries that exceed the available height are hidden and
return if space opens before they expire. Replacing an active
notification preserves its ID and place in the order. An unknown replacement
ID returns a D-Bus error. Each close icon
dismisses its own notification. A negative-one timeout uses the
urgency-specific default, zero keeps it open, and critical notifications stay
open for explicit dismissal. The active queue is limited to 64 entries.
Once an older entry becomes visible again, any timeout already started still
applies.

The panel's Notifications tab shows missed notifications newest first.
When an unacknowledged popup times out, its notification moves to history
and keeps its ID. The sender can replace it or recall it with
`CloseNotification`. Dismissing it from the panel closes the ID. Unacknowledged
notifications survive daemon restarts, and the daemon retains up to 64 across
popups and history. Transient notifications bypass persistent storage and
close on expiry. The database is stored under
`$XDG_STATE_HOME/plainroot/notifications/`, with `~/.local/state` as the fallback.

Popups and missed notifications show the supplied icon when it can be
resolved. Use a local file URI, an absolute file path, or a PNG or SVG icon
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
Panel history keeps these actions available while the sender is connected.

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
