# Portal responsiveness and resource ownership

The chooser must keep native path identity, selection and keyboard navigation intact
when a filter removes many disjoint rows. SaveFiles must propose unique names in
input order without reserving destinations. The portal keeps its existing D-Bus,
QML and installed provider interfaces.

## Chooser and SaveFiles

A single-shot zero-delay timer defers reconciliation until the view has received
the model's structural notifications. A row action or acceptance flushes it first.
Navigation and shutdown discard old work. One pass collects visible paths and
ineligible rows for the selection session and navigation cursor. The session
preserves hidden choices and range anchors. Only a successful, settled directory
change triggers a full source scan to prune missing entries. Cursor restoration
precedes preview updates and the cursor notification.

SaveFiles tracks the next suffix for each original native filename. A shared
set of claimed paths catches overlaps such as `a.txt` and `a (1).txt` before
`lstat`. Each attempt checks cancellation. Only ENOENT permits a new proposal.
No validation step creates a file.

## Search and MIME

The coordinator waits 120 ms after typing. Clearing a query restores the
unsearched view synchronously. Directory notifications coalesce before the UI
thread takes a snapshot. Queries reuse that snapshot until the source changes.
A worker receives implicitly shared value copies and a cancellation token.
At most one worker runs per chooser. A single pending refresh uses the latest
query, filter and directory when the worker finishes. Superseding a request
invalidates its token before its results can reach the proxy.

Successful MIME results use native paths and the source size, modification time
and mode. A new snapshot evicts missing or changed entries. A full refresh or
navigation drops the cache even when metadata is unchanged. Failed reads can
retry on the next request. The move-only descriptor closes on every exit.
Probes use nonblocking, close-on-exec opens and at most 4 KiB. Extension lookup
runs only on a miss. Shutdown cancels work without waiting for a blocked read.
The reader and preview service retain their asynchronous retirement paths.

## Wayland and Screenshot

The 10 ms dispatch timer runs only during preparation, bounded by the existing
one-second deadline. Qt reads the display. A live import drains pending private
events on event-loop wakeup and before applying a new surface role. Destruction
of the exported parent disconnects wakeups and prevents further parenting.
The chooser owns the import through teardown.

Screenshot encoding, staging and commit remain synchronous operations separated
by queued cancellation boundaries. Broker checks and cleanup precede the reply.
The installed encoder can retain pixels until it returns. A worker could
therefore retain pixels after a cancellation reply, or force cancellation to
wait for encoding. Publication also needs the same cleanup guarantee. Defer
both worker changes until the provider can guarantee cancellation and release.

Seven runs per size used the installed PNG encoder, a desktop-size gradient
with a panel and the repository's file-picker mockup, a QBuffer and QSaveFile
in a fresh temporary directory under the build tree. Median wall times in ms
exclude capture and review. These synthetic images measure local stalls and
do not predict every desktop's compression cost.

| Pixels | Encode | Stage | Commit |
| --- | ---: | ---: | ---: |
| 1920 × 1080 | 511.755 | 0.227 | 13.794 |
| 2560 × 1440 | 553.756 | 0.229 | 13.617 |
| 3840 × 2160 | 646.147 | 0.243 | 13.838 |

## Measurements and acceptance

The original binaries supplied the baseline. The repeat used the same local
Qt 6.12.1 installation, offscreen Debug chooser and optimized SaveFiles
validation. Alternating odd/even filenames produce one removal signal per
excluded row. Timing includes event processing and 1 ms polling. The middle
column isolates batching before debounce. Final timings include typing delay.
The baseline rebuilt visible selection once per removal, plus the explicit
search completion cursor pass. The final implementation reconciles once.

| Files | Removals | Before (ms) | Batched (ms) | Final (ms) | Final reconciliations |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 200 | 100 | 18 | 2 | 125 | 1 |
| 400 | 200 | 67 | 2 | 123 | 1 |
| 800 | 400 | 256 | 4 | 138 | 1 |

The empty-directory SaveFiles probe repeats `same.txt`. Baseline candidate
counts follow the previous triangular loop. Final counts measure actual
candidate inspections. Times use whole milliseconds.

| Names | Before probes | Final probes | Before (ms) | Final (ms) |
| ---: | ---: | ---: | ---: | ---: |
| 250 | 31,375 | 250 | 32 | 0 |
| 500 | 125,250 | 500 | 121 | 0 |
| 1,000 | 500,500 | 1,000 | 481 | 1 |
| 2,000 | 2,001,000 | 2,000 | 1,970 | 2 |

Regression checks use counts rather than timing limits. Fragmented filtering
must reconcile once, immediate actions must use the new order, and removed
choices must disappear only after settlement. Rapid changes must discard stale
work. Query-only changes must reuse MIME reads, including for distinct native
paths with equal display names. Check refresh, failures, overlapping names,
cancellation and filesystem errors.

Run the development and Screenshot-enabled private-bus suites, pinned formatting,
clean container acceptance and integration. Native acceptance requires manual
Wayland checks with `build/dev/native-check.sh open` and `open --nonmodal`.
Verify parenting and modality, close the parent while the chooser is open,
and cancel a separate request. Check the response and absence of leftover
windows. Offscreen tests cover preparation, role ordering and timeout.
