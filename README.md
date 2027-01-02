# HoloNight portal backend

For current build, test, container acceptance and provider workflows, see [DEVELOPMENT.md](DEVELOPMENT.md).

Standalone Qt Quick backend for `org.freedesktop.impl.portal.FileChooser`,
`org.freedesktop.impl.portal.AppChooser` and `org.freedesktop.impl.portal.Settings`.
Implements OpenFile, SaveFile, SaveFiles and independently cancellable Request objects.
Settings reads and watches the canonical appearance document through installed
`Holonight::AppearanceReader`, without the shell. Only changed projected values
emit notifications. Invalid updates retain the last valid appearance.
Settings reports version 1. ReadAll accepts exact namespaces and trailing
wildcards such as `org.freedesktop.*`. An empty list or empty selector returns
all supported namespaces.

Requires C++23, Qt >= 6.11 (including matching GuiPrivate development headers),
gio-unix-2.0, wayland-client, wayland-protocols, wayland-scanner and installed HoloNight packages:
HolonightFileBrowser Core/Quick/Search and HolonightQt Appearance/ThemeCatalog. The browsing package now comes
from the independent `holonight-file-browser` repository. CI pins its published revision
in `scripts/ci/providers.json`; use `task check -- --siblings /path/to/umbrella` to test
current sibling sources explicitly.

## Build and verify

See [DEVELOPMENT.md](DEVELOPMENT.md) for current native and container commands.

Direct CMake remains supported after providers have been installed:

```sh
cmake -S . -B build/acceptance -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX=/usr -DBUILD_TESTING=ON \
  -DCMAKE_PREFIX_PATH="$provider_prefix" -DQML_IMPORT_PATH="$provider_prefix/lib/qt6/qml"
cmake --build build/acceptance -j 4
ctest --test-dir build/acceptance --output-on-failure
python3 scripts/check-cpp.py build/acceptance
python3 scripts/check-format.py
cmake --build build/acceptance --target all_qmllint
reuse lint
```

`CMAKE_PREFIX_PATH` and CMake's `QML_IMPORT_PATH` accept semicolon-separated prefixes/import
directories. At runtime use a colon-separated `QML_IMPORT_PATH` if providers are outside
Qt's standard import path. Tests set the configured import paths automatically.
CTest uses isolated buses without desktop services and stages installation in a temporary
directory for real activation. It needs permission to bind private Unix sockets.

See [DEVELOPMENT.md](DEVELOPMENT.md) for current native and container commands.

## Qualified offline CI

See [DEVELOPMENT.md](DEVELOPMENT.md) for current native and container commands.

## Installation

```sh
DESTDIR="$staging_root" cmake --install build/acceptance
```

Installs the executable under libexec, the session activation service under
`share/dbus-1/services`, and `holonight.portal` under
`share/xdg-desktop-portal/portals`. Provider libraries/QML modules must be installed separately.
Select `holonight;gtk` for both FileChooser and Settings. The activation name is
`org.freedesktop.impl.portal.desktop.holonight`, at `/org/freedesktop/portal/desktop`.
Upgrade shell and backend together: the shell must no longer own the descriptor or
publish Settings. Replace `holonight-filechooser` with `holonight` in personal portal
configuration manually; no compatibility alias is installed. The umbrella installer
transfers unchanged descriptor ownership and preserves modified legacy files.
See [the local design](docs/sdd/unified-backend/DESIGN.md).

## Open With

In the active `portals.conf` or desktop-specific `<desktop>-portals.conf`, add this
entry under `[preferred]` and start a new session.

```ini
org.freedesktop.impl.portal.AppChooser=holonight
```

A file manager using the OpenURI portal with `ask=true` can then show HoloNight’s
Open With dialog. The portal broker supplies the applications and launches the
choice. File managers with a built-in chooser control their own Open With action.

When the choices first appear, Open With selects the last choice supplied by the
broker if available, then the current default for the file type, then the first
listed application. If a later update removes the selection, choose another
application before opening.

The info panel shows an image preview when available. Otherwise, it fits the
file’s themed icon into the preview area, using the supplied MIME type first
and then the filename. If the theme has no matching icon, the panel uses the
bundled generic file glyph in the theme’s secondary text color.

Use Ctrl+F to search, Down to enter the list, arrows to move the keyboard cursor,
Space to select and Enter to open. Double-click opens a row. Escape cancels.
The checkbox starts unchecked. With **Always use this application** checked,
the chooser saves the default through GIO when it completes the Open request.
Cancelling while activation is pending leaves the association unchanged.
This affects other applications that use the same associations. If saving fails,
retry or uncheck the box to open once.

For manual acceptance, use a disposable file type with two installed handlers.
Open a local image from a portal-aware file manager and check parenting, modality,
the preview and the current handler. Cancel and verify that nothing launches.
Open once with the other handler and verify the launch. Repeat with the checkbox
checked, then reopen the chooser and confirm the new Default badge. Check that
ordinary opening uses the saved handler and restore the original association.
See the [AppChooser design](docs/sdd/app-chooser.md).

## Staged Screenshot and PickColor

Build against the installed `HolonightScreenshot::Capture` package with
`-DHOLONIGHT_PORTAL_SCREENSHOT=ON`. The stock broker manages screenshot
permissions and document export. See the [Screenshot design](docs/sdd/screenshot.md).

## Staged Access dialog

Build with `-DHOLONIGHT_PORTAL_ACCESS=ON` to install the Access descriptor.
The option defaults to off. In the session's active `portals.conf` (or
desktop-specific `<desktop>-portals.conf`), set these entries under `[preferred]`
and start a new session so the stock broker reads them.

```ini
org.freedesktop.impl.portal.Access=holonight-access
org.freedesktop.impl.portal.Screenshot=holonight
```

Access routing also applies to other prompts the broker routes through
`org.freedesktop.impl.portal.Access`. The centered layer surface is placed on
the primary output independently of the supplied parent window. Restore the prior
session preference to switch Access back to its previous backend. See the
[Access design and rollout gate](docs/sdd/access.md).

## Manual native checks

```sh
bash build/acceptance/native-check.sh multi
bash build/acceptance/native-check.sh save
bash build/acceptance/native-check.sh directory
bash build/acceptance/native-check.sh open --nonmodal
bash build/acceptance/native-check.sh unparented
```

The test host shows a parent and exports it through xdg-foreign-v2. Its request waits
for a human response without the default short D-Bus timeout. Interact manually to
check parenting, modality, parent disappearance, placement, cancellation and keyboard flow.
No pointer movement, focus changes or synthetic input are automated by this native host.
The offscreen regression suite exercises keyboard input in an isolated fixture.

Keyboard: j/k move the cursor, h goes up, l enters a folder, / focuses folder search,
Ctrl+L focuses location, Space toggles selection, Enter enters a cursor folder or accepts
files. Ctrl+H toggles dotfiles and hidden folders.
Folder search starts 120 ms after typing pauses. Clearing the query restores the
current file type and hidden-file filters immediately.
In single-selection mode, clicking an entry or moving with j/k selects it; activating a
file replaces any previous selection. The accept button uses the selected folder, including
for SaveFiles, or the current folder if none is selected.
When Open uses the cursor because no file is selected, changing the target during
validation cancels that attempt. Press Open again to accept the new target.
In file mode, Open on an unselected folder browses into it. The visible heading
identifies the selection mode; Places uses compact shared delegates and scrolls.
SaveFile focuses its filename. Multi-selection is explicit and survives filtering, while
navigation clears it. SaveFile requires overwrite confirmation; SaveFiles numbers collisions
in input order. Neither operation creates or reserves a destination.

The picker uses adjoining themed panels with a purpose heading for each of the six
modes. Both sidebars use Files’ 220-pixel width and themed surfaces. Back, Forward,
and Up appear in the toolbar above the listing and preview; navigation history is
local to each request and preserves native path bytes. At 900 pixels and wider, a 220-pixel preview is docked beside the listing;
on narrower windows, Show preview opens a dismissible drawer. Escape dismisses
the preview or Additional options before cancelling the request. Caller options
scroll in that popup and retain their values when it closes. Save File fields sit
below the listing; open-mode file types move there on narrow windows. Validation
messages scroll above the fixed Cancel and caller-provided accept actions.
See the [layout design](docs/sdd/picker-layout/DESIGN.md).

No recursive search, thumbnail browsing, bookmarks, devices, X11 parenting or
additional portal interfaces. Compositor and real-broker document-access acceptance are
recorded separately from local automated verification in the [SDD](docs/sdd/filechooser/README.md).

## Navigation style

Choose **Settings → Keyboard → Navigation style** to use Standard (the default) or
Vim navigation in Files, the standalone file chooser, and the Bluetooth popup. The preference
applies live, independently of Shell; text editing remains conventional. Standard
keeps arrow, Home/End, Page Up/Down and Tab navigation. Vim adds h/j/k/l, gg/G,
counts, Ctrl+U/D half pages and Ctrl+H/J/K/L panel focus where supported. In file
lists h/l go to parent/open; in grids they move horizontally. `.` toggles hidden
files; Alt+D edits the location. Text fields and modal dialogs isolate navigation.

The shared preference is in `$XDG_CONFIG_HOME/holonight/config.toml`, or
`~/.config/holonight/config.toml` when XDG_CONFIG_HOME is unset:

```toml
[input]
navigation = "vim-navigation"
```

Use `navigation = "standard"` or remove the key to restore Standard. Missing files
are never created by readers. Valid replacement/deletion applies live; invalid
updates retain the last valid setting and expose reader diagnostics. Settings Save,
Discard, reset and conflict resolution apply to this preference. Edits preserve
Shell sections, comments and unknown keys; appearance stays in its own document.

For manual migration from the unreleased `input.toml` contract, copy its `profile`
value into `[input].navigation` in `config.toml`. The old `version` and `profile`
keys are no longer read. Old files are never deleted automatically. There are no
application-specific navigation overrides.

### Isolated image acceptance

Ordinary CTest and container `task check` run the portable inventory in
`tests/lanes.json`. Enumeration rejects unassigned, overlapping or stale entries.
Container success does not establish isolated preview acceptance.

With a host-native build against `$PREFIX`, run the required host selection:

```sh
QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software \
  QML_IMPORT_PATH="$PREFIX/lib/qt6/qml" \
  task test:isolated RUNTIME="$PREFIX/libexec/holonight-images/runtime" \
  FIXTURES="$FIXTURES"
```

`FIXTURES` contains the umbrella gate's `01-red.png`, `02-blue.png` and
`03-vector.svg` fixtures. The selection covers rendered pixels, unavailable
runtime, timeout, cursor/selection cancellation and request retirement. It uses
the private non-activating portal bus without replacing Images' real session bus.
Missing runtime inputs, skipped host tests and incomplete results fail.
Before publication run the umbrella `scripts/check-isolated-previews.py` gate
against a disposable host-native installed prefix; see the umbrella isolation note.
