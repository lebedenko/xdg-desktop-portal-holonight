# M1 — Asynchronous portal PNG encoding

The [original Screenshot design](screenshot.md) describes the broker policy,
capture and review interfaces. M1 changes how approved images are encoded
and how the backend retires requests. Screenshot v3, PickColor, compression
settings and the installed capture package stay unchanged.

## Ownership and lifecycle

The request thread authorizes the broker, acquires the frame and manages
review. Only a checked, non-interactive desktop capture or an explicit Share
can move to Encoding. PickColor returns its color directly.

Each request owns a private `ScreenshotExportCoordinator`. A value copy of
the provider-owned QImage shares immutable pixels. The worker moves that
snapshot out of the QtConcurrent runnable so a retained runnable cannot
extend the pixel lifetime. It checks the submission token before entering
the encoder and calls the installed `screenshot::encodePng` with a local
QBuffer. The image and buffer leave scope before the worker reports its bytes
or diagnostic. The worker never needs a request pointer or D-Bus connection.

The request owns the QFutureWatcher connection. A fresh token identifies the
submission independently of a reusable D-Bus object path. On completion the
request thread checks the token, stage and broker ownership. Success queues
staging in a private runtime directory, then queues QSaveFile commit. Both
steps check stage and broker again. Only a delivered success reply preserves
the directory. All other paths discard staged output.

## Cancellation and shutdown

Close and broker loss return 1. Layout invalidation, shutdown, encoding and
publication failures return 2. The first cancellation wins. Cancelling
invalidates the token, releases request-owned images and drops staged data.
A queued worker skips compression. Once encoding starts the synchronous
provider must return before its image can be released. Late output is ignored.

Until the watcher reports completion the handle stays registered, repeated
authorized Close calls queue their replies and new captures remain busy.
Finalization sends one terminal response with empty results on failure,
answers pending Close calls and releases admission. On SIGINT, SIGTERM or
bus disconnect the backend stops admission and drains the active request
before unregistering and signalling the application to quit. The event loop
continues to dispatch Settings during the drain.

## Measurements

Release builds of portal revision `ab93eca` and M1 used the same host
capture package and private D-Bus harness. Each row shows baseline → M1.
Times are in milliseconds. Five successful exports alternated with five
immediate Close calls per fixture. The harness submitted ReadAll just after
Share and sampled the event loop at approximately 0.5 ms intervals. The gap
is the median of each successful run's longest interval. Export ends at the
URI reply. Close latency runs from submission near Share to the last worker
or request reference releasing the instrumented QImage. RSS is the process
high-water mark in MiB, including the fixture.

| Input | Loop gap | ReadAll | Export | Close to release | Peak RSS |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1920 × 1080 | 503.4 → 1.1 | 504.6 → 1.3 | 506.5 → 510.1 | 502.2 → 508.9 | 61.4 → 61.6 |
| 2560 × 1440 | 535.6 → 1.3 | 536.8 → 1.3 | 538.7 → 557.3 | 539.2 → 555.5 | 67.5 → 68.0 |
| 3840 × 2160 | 646.9 → 1.3 | 648.2 → 1.3 | 649.9 → 671.0 | 641.0 → 670.3 | 85.5 → 85.5 |
| UI | 187.1 → 1.1 | 188.0 → 1.3 | 189.8 → 195.2 | 188.9 → 192.3 | 78.4 → 78.3 |
| Mixed monitors | 3309.2 → 12.9 | 3327.7 → 1.3 | 3329.3 → 3253.6 | 3315.0 → 3344.8 | 161.1 → 162.0 |

The first three fixtures center the file-picker mockup over the existing
gradient desktop. UI and mixed monitors use Screenshot's M17 images.
Median export time and peak RSS each stayed within 10% of baseline.
File writes and commit still run on the request thread. Mixed-monitor
compression can still delay retries and shutdown for several seconds.
Cooperative cancellation is deferred to M2.

## Acceptance on 2027-01-02

The private-bus tests gate worker entry, the encode path and delivery after
pixel destruction. They exercise duplicate Close, same-handle retry, broker
loss and reacquisition, a screen geometry signal, shutdown, cancellation
before commit and a forced rename failure. A cleanup callback observes
release of the shared pixel storage. Decoded PNG comparisons include a
translucent pixel and a supplied area crop. Native selection remains a
separate manual check.

The clean Release build with Screenshot and Access enabled consumed
`HolonightScreenshot::Capture` from the system CMake package. All ten
CTest cases passed across the suite and the staged activation rerun.
All eight cases passed with both options disabled. The initial SIGTERM
check exposed a process that could remain alive after service removal.
Queueing application exit after shutdown completion fixed both activation
orders in both builds.

Formatting and REUSE passed. QML lint completed with an unresolved QImage
warning in AppChooser.qml. Focused clang-tidy still reports pre-existing
Screenshot diagnostics. Comparison with the baseline found no new ones.

Manual Wayland acceptance remains open. Verify approval and rejection,
Escape and Close, scaled area selection across outputs, and opening the
returned URI in a viewer. Compare the decoded result with the approved
preview, including the output seam.
