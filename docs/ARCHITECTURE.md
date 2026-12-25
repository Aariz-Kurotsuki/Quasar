# ATLAS Disk architecture

ATLAS Disk is split into a display-free C99 core under `src/core/` and an
optional GTK3/Cairo UI under `src/ui/`. The CLI in `src/main.c` links the core
with either the GTK UI or a small stub when GTK3 is unavailable.

## Core modules

- **`scan.c` / `scan.h`** — the directory walker. `disk_scan` validates the
  root with `stat` (following a symlink at the root only), then walks with
  `open(O_DIRECTORY|O_NOFOLLOW)` for subdirectories and `fdopendir` /
  `readdir` / `fstatat(AT_SYMLINK_NOFOLLOW)` for entries. Symlinks are never
  followed below the root. Regular files with `st_nlink > 1` are looked up in
  an open-addressed `(dev, ino)` hash set; duplicates are recorded as children
  with zero size so they still appear in counts, while totals are counted
  once. Each directory keeps the 32 largest non-directory entries and folds
  the remainder into an `OTHER` node (`other files (N)`). Totals use saturating
  addition. Unreadable directories, stat failures and depth limits (>256)
  increment `errors` instead of aborting. Nodes are sorted by allocated bytes
  descending (apparent size and name break ties). `DiskProgress` carries a
  mutex-protected snapshot plus a `volatile sig_atomic_t` cancel flag and an
  atomically replaced current-path buffer for the progress bar/status.
- **`util.c` / `util.h`** — byte/number formatting, strict UTF-8 validation
  and safe output (`disk_write_utf8`, `disk_json_string` with `\ufffd` for
  invalid bytes), bounded small-file reads (reject non-regular files, >max,
  NUL bytes), `disk_mkdir_p` and `disk_write_atomic` (temp file + fchmod +
  fsync + rename, preserving existing mode).
- **`json.c` / `json.h`** — shared flat-object JSON field extraction:
  validates the whole document (strings decoded, nested values skipped with a
  depth limit, trailing garbage rejected), with an exact/truncation
  distinction, plus a string writer that delegates to the validated escaper.
- **`treemap.c` / `treemap.h`** — display-free squarified treemap layout.
  `disk_treemap_layout_ex` chooses allocated or apparent weights; children are
  sorted by weight, grouped into rows with the squarified worst-ratio test,
  and emitted parent-before-child so `disk_layout_hit` can scan backwards for
  the deepest rectangle under a point. Zero-weight children are skipped, tiny
  rectangles (<1 px²) are dropped, and output is capped at 40,000 rectangles
  and depth 32. No tree node is modified.
- **`report.c` / `report.h`** — text tree report (aligned columns, depth and
  top-child limits, `... N more entries`) and JSON report (contract-v1
  envelope with `present:true/false`, totals, `elapsed_ms` and nested
  `children`). All names pass through UTF-8-safe/JSON-safe writers.
- **`status.c` / `status.h`** — builds the contract-v1 status JSON in memory
  and writes it atomically to `<cache>/atlas-disk/status.json`; removes it on
  exit; `--status` prints the stored file or a `present:false` object.
- **`mesh.c` / `mesh.h`** — passive, read-only reader for sibling contract-v1
  status files (`atlas-terminal`, `atex`, `atfind`, `atlas-edit`,
  `atlas-monitor`) under the cache root. Reads are bounded to 64 KiB, parse
  through `json.c`, require a
  matching `node` id and `present:true`, and treat dead pids as absent
  (AT-Find is allowed to have no pid). Produces a compact statusline summary,
  multiline details, structured JSON and the `--mesh` text output. Nothing is
  polled or spawned.

## UI (`src/ui/disk_ui.c`)

- A `GtkWindow` with a header bar (Back, Up, custom path/name title,
  Allocated/Apparent toggle, Rescan), a `GtkDrawingArea` treemap and a bottom
  bar with an ellipsized status/hover label and pulsing progress bar.
- **Scanning** — `start_scan` allocates a `ScanJob` (its own path copy,
  `DiskProgress` and result slot) and runs `disk_scan` on a detached pthread.
  The worker schedules `scan_done_idle` with `g_idle_add` and never touches
  GTK. Starting another scan or destroying the window sets the job's cancel
  flag and detaches it from the UI; a superseded job frees its own result when
  its idle callback notices it is no longer current. A 100 ms main-loop timer
  pulses the progress bar, shows progress text and writes `state:"scanning"`
  status at most every 250 ms. Completion replaces the tree, resets zoom
  history, writes `state:"idle"` status and chooses allocated weight unless
  the tree has no allocated bytes.
- **Rendering** — `draw_cb` rebuilds the layout when size, view or weight mode
  changes, then paints each rectangle with an HSL colour derived from an FNV
  hash of its name and its depth, a thin dark border, a clipped Pango name
  label (plus size on large tiles) and a white outline around the hovered
  rectangle. The root rectangle supplies the dark canvas background.
- **Interaction** — motion picks the deepest rectangle under the pointer and
  updates the bottom label; click zooms to the clicked directory (or the
  parent of a clicked file), pushing the previous view onto a heap history
  array; Back/Up/Backspace/Esc/Alt+Left and mouse back navigate; the toggle
  re-weights the layout; Rescan/F5 restarts the scan; Terminal/Ctrl+T resolves
  the current directory with `disk_node_path`, looks up `atlas-terminal` with
  `g_find_program_in_path`, and spawns it through `g_spawn_async` with the
  folder as working directory (GError or a missing program produces a modal
  error dialog; the action is ignored while a scan job is running);
  q/Ctrl+Q closes.
- **Shutdown** — cancels any running scan, removes the status timer, frees
  layout/tree/history and deletes `status.json` before quitting the GTK loop.

## Tests

`tests/test_core.c` links only the core and covers helper formatting and
UTF-8/JSON escaping, bounded reads and atomic writes/mode preservation, JSON
field parsing and malformed-input rejection, scanning (hardlinks, symlinks,
top-file cap and `other files`, sorting, unreadable/missing/non-directory
roots, cancellation), treemap partition/bounds/hit-testing and weight modes,
text and JSON reports, status path/write/remove, and mesh parsing for present,
no-pid, dead-pid and malformed nodes.
