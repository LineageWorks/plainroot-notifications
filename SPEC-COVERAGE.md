# Freedesktop notification coverage

The target is the [Desktop Notifications Specification 1.3](https://specifications.freedesktop.org/notification/latest/).
The Wayland daemon advertises a capability after its behavior is verified
through the daemon and a real desktop consumer. The headless daemon serves the
protocol test fixtures.

## Delivery order

1. **Body content (delivered).** Complete `body-hyperlinks` and `body-images` on top of
   existing `body` and `body-markup`. Use the system URI handler on explicit
   activation and show local body images at up to 200 × 100 logical units.
   Test nested emphasis, keyboard activation, RTL, unavailable local images,
   replacement, and the history view.
2. **Protocol and actions (delivered).** Verify the standard methods and close reasons
   against the spec, including unknown replacement IDs, expiry, and replacement
   of the entire payload. Add `actions`, default activation, `action-icons`,
   and `ActionInvoked`. Add `ActivationToken` when the compositor can issue
   a token for the triggering input event. Test signal delivery and ordering
   using separate D-Bus clients.
3. **Sender metadata and placement (delivered).** Implement the planned `desktop-entry`
   icon fallback, optional sender label, category parsing, and the paired
   `x`/`y` hints. Constrain placement to the selected output. Retain existing
   handling of urgency, transient notifications, and legacy image hints.
4. **Retention (delivered).** Add `resident` action behavior and a notification lifecycle
   that supports `persistence`. Keep explicit dismissal and sender recall
   coupled to the live notification ID. Verify expiry, retained history,
   daemon restart, transient entries, and action delivery at each state.
   Persisted IDs can be restored, replaced, or withdrawn. Add panel controls
   for invoking actions on retained notifications whose sender is still active.
5. **Sound (delivered).** Integrate notification playback for `sound-file` and
   `sound-name`, with `suppress-sound` taking precedence. Verify themed sound
   lookup and playback lifecycle before advertising `sound`.
6. **Static icons and interoperability (delivered).** Verify icon priority and the
   deprecated `image_data`, `image_path`, and `icon_data` hints. Exercise
   installed D-Bus activation and replacement with both Plainroot and
   independent clients.

Plainroot advertises `icon-static`. The 1.3 raw image hint carries one image. The
spec makes `icon-static` and `icon-multi` mutually exclusive. The image
array described by the older 0.7 protocol belonged to that revision's
different `Notify` signature.
[Current icon formats](https://specifications.freedesktop.org/notification/latest/icons-and-images.html)
[0.7 protocol](https://galago-project.org/specs/notification/0.7/x395.html)

Check each phase with the [protocol and Wayland test plans](LIVE-TESTING.md).
The [capability table](https://specifications.freedesktop.org/notification/latest/protocol.html)
and [standard hints](https://specifications.freedesktop.org/notification/latest/hints.html)
define the compatibility surface.
