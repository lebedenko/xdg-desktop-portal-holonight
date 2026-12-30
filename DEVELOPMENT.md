# Development

Before changing portal dialogs and chooser rows, read the umbrella theme usage rules
([coordinated checkout](../docs/design/theme-usage.md) · [standalone](https://github.com/lebedenko/holonight/blob/main/docs/design/theme-usage.md)).

`task build` and `task test` call CMake and CTest directly. Install dependencies first;
CMake reports missing packages and never downloads them. Use `cmake --preset dev
-DCMAKE_PREFIX_PATH=/path/to/prefix` for an additional installed provider prefix.
The development preset enables tests; `release` stages optimized builds.
clangd uses `build/dev/compile_commands.json`.

`task format` uses the pinned image. `task check` is the acceptance gate: fresh provider
builds, build, tests, format, static analysis, applicable QML checks and REUSE.
`task check:integration` adds Release staging and project runtime checks. GitHub invokes
the same launcher with `integration`; no additional validation is hidden in the workflow.
The only host launcher prerequisites are Python 3, Git, tar and Docker, plus Task for aliases.
Builds and clang-tidy use all available CPUs by default (`nproc` inside the container).
Set `JOBS=4 task check` to override the job count. Native component builds use Ninja
defaults; use `CMAKE_BUILD_PARALLEL_LEVEL=4 task build` to limit those.
Image, tool versions and the selected job count appear in the acceptance log. Logs and fresh builds stay under
ignored `build/acceptance/`; downloaded sources are reused under `build/sources/`.

Standalone checks automatically acquire the exact sources in `scripts/ci/providers.json`.
For simultaneous provider/consumer development, explicitly run
`task check -- --siblings /path/to/umbrella`. This uses current sibling files, including
edits. Final umbrella integration uses its gitlinks; never substitute sibling mode for it.
Provider sources are built with ordinary CMake into a disposable prefix. QMarkdown is
an independently installed package in the shared image and is not owned by our installer.

Routine fixes need tests and a commit explanation. Substantial designs use one SDD;
cross-project work uses one umbrella contract note. Keep execution logs out of Git.

## File-picker demo

Run `task demo` to build the development preset and open a window with six file-picker
buttons, an Open With button and a selectable, scrollable activity log. The native probe hosts the
locally built backend on a new private D-Bus session; no installation or desktop
portal configuration changes are needed. Existing native probe modes remain available.
Open With uses the sample PNG in `docs/mockups` and lists installed PNG handlers.
It logs the selected application ID. Default changes apply only during the demo
session and are discarded when the demo exits.
The demo starts in the home directory. Save operations return destination URIs
without creating files. Close the demo window to shut down pending requests and
the local backend.

Manual acceptance: inspect Open File, Open Files, Select Folder, Select Folders,
Save File and Save Files. Repeat at widths above and below 900 pixels, down to 600.
Check docked preview versus Show preview drawer, Escape dismissal and unchanged
selection after resizing. Check save fields, file types, Additional options with
long labels, and scrolling validation while both action buttons remain reachable.
Open and close each picker, accept and cancel selections,
and check multiple returned URIs in the log. Verify Wayland parenting and modality;
export falls back to an unparented chooser after one second. Repeat requests to
fill the log, select and copy text, scroll upward while another result arrives,
and confirm new entries follow only when already at the bottom. Startup failures
should remain visible with disabled buttons. Desktop interaction is manual.
