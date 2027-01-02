# Chooser state, models and worker boundaries

## Intent and compatibility

Keep request completion on the GUI thread and make delegate work independent
of the number of selected paths. Preserve installed providers, native byte paths,
broker IDs, permissive option conversions, portal result signatures and the
existing theme, keyboard and pointer semantics. Settings supports exact names,
empty selectors and trailing stars, with read-only version 1 alongside
AppChooser version 2. Access and Screenshot remain independent.

## Decisions and private interfaces

* An activation owns its ID, persistence intent, generation and 400 ms deadline.
  Removal, hiding or stop discards it. Only a current eligible completion may
  write a default. The window permits one native request until its token arrives.
  A retry can therefore lose a token but cannot consume an earlier token.
* Application discovery passes values through QtConcurrent. One watcher and
  one replaceable pending input bound work per chooser. Generation checks
  prevent stale commits. Removal takes effect before discovery. A typed list
  model maps visible indexes to grouped records and exact IDs to rows.
  A recycling ListView draws section edges and keeps its cursor independent.
* SelectionSession owns order, ranges and hidden selections. EntryFilter
  caches native membership for a Boolean role. A role update never triggers
  structural reconciliation. Prepared globs and MIME prefixes live as long as
  the active filter. Search matches before probing and retains successful
  results for unchanged metadata across queries.
* ValidationCoordinator owns cancellation, progress and overwrite retries.
  Workers return expected native paths or a typed failure and never mutate
  files. Controller owns messages, history, input collection and replies.
  Validation and directory errors take precedence over the initial fallback
  notice. Property changes are reported independently. A stable choice model
  stores option metadata once and changes only the selected role.

## Acceptance

Run isolated protocol, model, recovery, worker-gate and QML tests. Check
operation counts for large selections, MIME reads and live delegates and
record timings under build. Run native and clean container suites, lint,
formatting, quality and runtime integration. Manually compare Wayland
parenting, activation, association persistence, group boundaries, narrow
layouts, keyboard cursor and focus using the existing native procedures.
