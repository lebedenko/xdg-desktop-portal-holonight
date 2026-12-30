# Open With

HoloNight implements AppChooser v2 at the existing desktop object. The OpenURI
broker owns the candidate list and the eventual launch. The backend returns the
exact offered ID, preserving a supplied `.desktop` suffix. It never starts an
application itself.

## Request lifecycle

`ChooseApplication` accepts `ossasa{sv}` and delays its `ua{sv}` reply. The request
shares the FileChooser handle registry, Close object and presenter. The broker
must own `org.freedesktop.portal.Desktop` when it chooses, updates or closes.
Changing the owner cancels its pending dialogs. Each request completes once.
Success returns `choice` and, when available, a fresh Wayland activation token
requested with the last input serial. A 400 ms deadline bounds the wait.
Cancellation returns 1 and failure returns 2, both with empty results.
The Wayland parent adapter prepares the window before showing it. Modality
defaults to true.

`UpdateChoices` accepts `oas` and replaces the offered list. Only the original
broker can update its outstanding handle. A surviving selection stays selected.
Removing it clears the choice, including during token acquisition.

## Applications and defaults

The private controller resolves desktop IDs with GIO. It keeps the first occurrence
of each ID and preserves broker order within Recommended and Other. Recommendations
include the current MIME handler. Missing entries remain selectable by ID and use
the generic icon. Initial selection prefers the offered last choice, the offered
default and then the first displayed row.

Filtering matches localized names, descriptions and IDs. The keyboard cursor
moves independently of the committed choice. Open requires a visible selection.
Changing the choice clears the checkbox. Only resolved applications with a valid
file MIME type can be saved. GIO writes the current user’s default before success.
A failed write leaves the dialog open for retry or one-time use.

## Preview and layout

A local file URI supplies the native bytes for an asynchronous stat. Only regular
files reach the installed PreviewService. The card shows the image, dimensions,
size, location, modification time, MIME type and handler when available. A
basename, remote URI or unavailable file uses supplied details and a generic icon.
The dialog stacks the card above the list at narrow widths and keeps actions
outside the scrolling area. Shared delegates provide solid accent selection and
independent keyboard focus.

## Acceptance

Run `ctest --preset dev -R portal-app-chooser-tests` for the private bus, isolated
XDG associations, native path preview and offscreen keyboard, layout and appearance
checks. Run `task check` and `task check:integration` for container acceptance.
Follow the [manual Open With procedure](../../README.md#open-with) in a Wayland
session to verify parenting, launch, cancellation and reopening with the saved
default.
