# Hyprland Screenshot and PickColor

Build with `-DHOLONIGHT_PORTAL_SCREENSHOT=ON` after installing
`HolonightScreenshot::Capture`. Set `CMAKE_PREFIX_PATH` to the provider’s
installation if it is outside the system search path. The option installs
the Screenshot descriptor entry and exports both methods on the existing
desktop object. The build defaults to leaving Screenshot routing available
to the desktop’s current backend.

The backend implements Screenshot v3 with Screen and Area (mask 5).
Interactive Screenshot starts in Area mode and offers Desktop. An explicit
target opens the requested mode. The fullscreen frozen review names the
requesting app. Area uses the same crop and annotation tools as the standalone
CLI. Desktop shows the whole captured frame. Share confirms the displayed
screenshot. PickColor explains that clicking a pixel shares its color and
returns only three normalized sRGB channels. Escape and Cancel end any review.
[Screenshot contract](https://flatpak.github.io/xdg-desktop-portal/docs/doc-org.freedesktop.impl.portal.Screenshot.html)

Only the unique D-Bus owner of `org.freedesktop.portal.Desktop` can request
capture. After validating the call, the backend acquires the desktop into
private memory before opening a surface. The provider uses that frame for
both preview and export and verifies the output layout again at confirmation.
The fullscreen overlay covers all captured outputs even when the caller supplies a parent window. Choosing Desktop only changes the preview. Share Desktop authorizes delivery of the full frame.
A broker-authorized non-interactive Desktop request skips review.
[Broker permission handling](https://raw.githubusercontent.com/flatpak/xdg-desktop-portal/1.22.1/src/screenshot.c)

The backend exports one request at a time. Close, broker loss and shutdown
stop acquisition and layout checks, close the surfaces, and release the
application’s frame and preview references before replying. Late callbacks
have no effect. This cleanup releases resources through their normal
lifetimes. Acquisition and layout failures return empty results.

After Share, a queued step on the request thread encodes the approved image
in memory and immediately releases the raw image. A separate queued step
rechecks the broker owner before publishing the PNG to a private directory
under `XDG_RUNTIME_DIR`. Cancellation before publication discards the bytes.
A successful reply gives the broker a file URI for document export. Failed
delivery removes the PNG and its directory. The backend also checks broker
ownership before sending a successful color reply.
[Request contract](https://flatpak.github.io/xdg-desktop-portal/docs/doc-org.freedesktop.impl.portal.Request.html)

Run the focused private-bus tests and staged service activation with
Screenshot enabled. For native acceptance, use the staged Hyprland routing and
manual checks in the umbrella integration note. With animations enabled and
ordinary compositor settings, compare the former prompt area with solid and
patterned references. Compare the Flatpak export and preview for an arrow
across a mixed-scale seam, then check Escape and PickColor.

The review requires no compositor-specific rules. Acquisition currently
uses the capture package’s Hyprland or wlroots layout adapter. Native acceptance
on Hyprland, Sway and labwc gates default routing.
The opt-in [Access backend](access.md) can handle the stock broker's separate
permission prompt before acquisition.
