# Layer-shell Access backend

The stock broker calls AccessDialog on the desktop object. The backend validates
the caller against the broker's current unique D-Bus name, exports Request.Close
at the supplied handle, and displays the title, subtitle, body, labels, icon and
choices. The card uses the primary output and reserves no desktop space. Layer
shell places it independently of the parent-window identifier. Modal requests use
exclusive keyboard interactivity. Non-modal requests use on-demand interactivity.
Deny returns response 2. Escape and Request.Close return response 1.

Allow disables and hides the card and commits empty pointer input and no keyboard
interactivity. The window stays mapped. The render thread waits for the swap
following scene-graph synchronization with the hidden card. The GUI thread
requests `wp_presentation` feedback for a damaged commit on the same Wayland
surface. The method returns a D-Bus failure if feedback is unavailable, discarded,
or still pending after two seconds, or if the surface or its output disappears.
A compositor-confirmed presentation is required to return response 0 and any
selected choices.

The backend unexports the request before replying. The transparent surface stays
mapped for a validated Screenshot call with the same handle and broker owner.
A matching call takes over cleanup at the end of acquisition, including failure or
cancellation. An unmatched surface expires after five seconds. Broker loss and
shutdown retire the surface. An overlapping prompt, or a capture while the card
is visible or clearing, receives `org.holonight.Portal.Error.Busy` and can be retried
as a fresh request. Access requests can also retry after an active capture or a
short-lived transparent hold.

The optional Access-only descriptor shares the existing backend activation name.
The stock broker owns its saved decisions and dispatches Screenshot v3 after
approval. See the [umbrella rollout gate](../../../docs/initiatives/hyprland-screenshot-portal.md)
for compositor, input restoration, capture fidelity and routing checks.
