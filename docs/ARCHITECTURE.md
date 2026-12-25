# Quasar architecture

Quasar (binary and node id `atlas-disk`) is split into a display-free C99 core
under `src/core/` and an
optional GTK3/Cairo UI under `src/ui/`. The CLI in `src/main.c` links the core
with either the GTK UI or a small stub when GTK3 is unavailable.

## Core modules

- **`scan.c` / `scan.h`** — the directory walker. `disk_scan` validates the
  root with `stat` (following a symlink at the root only), then fans the walk
  out over a bounded worker pool (the calling thread is one of them). Worker
  count starts from online CPUs capped at four, is lowered by the cgroup v2
  `cpu.max` / v1 CFS quota (resolved through `/proc/self/cgroup`, walking
  ancestor groups), and is capped at two when the target device is rotational.
  Rotational detection reads `/sys/dev/block/<maj>:<min>/queue/rotational`,
  falls back to the parent whole-disk queue for partitions, and for anonymous
  btrfs/overlay devices resolves the longest-prefix mount source from
  `/proc/self/mountinfo` before probing; every failure leaves the worker count
  unchanged, so unknown, RAM-backed and network filesystems use the CPU cap.
  `ATLAS_DISK_THREADS=1..8` overrides the result for tests. Each directory is
  one task; a worker opens it with
  `open(O_DIRECTORY|O_NOFOLLOW)`, reads it with `fdopendir` / `readdir` /
  `fstatat(AT_SYMLINK_NOFOLLOW)` (entries whose `d_type` is `DT_DIR` skip
  the stat and are confirmed when opened) and queues its subdirectories.
  A directory's node is attached to its parent when it and all descendants
  finish (`pending` counter, sorted then), so totals stay exact and the tree
  is built bottom-up from any number of threads. Symlinks are never
  followed below the root. Regular files with `st_nlink > 1` are looked up in
  an open-addressed `(dev, ino)` hash set protected by its own mutex;
  duplicates are recorded as children with zero size so they still appear in
  counts, while totals are counted once. Each directory keeps the 32 largest
  non-directory entries and folds the remainder into an `OTHER` node
  (`other files (N)`). Totals use saturating
  addition. `DiskNode` keeps its name bytes inline in the same allocation as
  the node (one malloc/free per entry, 80 bytes plus the name on 64-bit), uses
  32-bit child counts and reserves each directory's exact final child capacity
  (files, aggregate and queued subdirectories) in one realloc. Unreadable
  directories, stat failures and depth limits (>256) increment `errors`
  instead of aborting. Nodes are sorted by allocated bytes
  descending (apparent size and name break ties). Workers accumulate counters
  locally and add them to `DiskProgress` under its mutex in batches (every
  512 entries and once per directory), which avoids per-file lock traffic; the
  snapshot also carries a `volatile sig_atomic_t` cancel flag and the current
  path for the progress bar/status. Workers set the Linux best-effort I/O
  priority to level 7 so a scan on a busy disk does not starve interactive
  apps. A failure or cancellation aborts the pool, drops in-flight partial
  trees and joins every worker before `disk_scan` returns.
  `disk_collect_top(node, use_disk, max, out)` selects the largest `max`
  non-aggregate entries in a subtree (skipping the view itself, `OTHER` nodes
  and zero weights) with a bounded best-first frontier heap ordered by weight
  descending then name; a popped directory pushes its children, and the final
  result is sorted with the same ordering. Allocation failure returns what
  fits (or 0) without modifying the tree.
- **`util.c` / `util.h`** — byte/number formatting, strict UTF-8 validation
  and safe output (`disk_write_utf8`, `disk_json_string` with `\ufffd` for
  invalid bytes), bounded small-file reads (reject non-regular files, >max,
  NUL bytes), `disk_mkdir_p` and `disk_write_atomic` (temp file + fchmod +
  fsync + rename, preserving existing mode). `disk_fs_info(path, out)` fills
  a `DiskFsInfo` from `statvfs` (block size fallback when `f_frsize` is 0,
  saturating total/free/available math, `used = total - free`, `avail` capped
  at `total`); any failure leaves `ok = false` and zeroed fields.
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

- **Home screen** — the `home` stack page offers checkboxes for existing
  standard locations (Home, common folders under it, Root), a tri-state
  **Check all** toggle, **Other folder…** (adds any chosen directory as a
  target), a live selection count and **Analyze**. Checked paths are passed as
  a multi-root scan; their results are combined under a synthetic **Selected
  locations** root. With no path on the command line Quasar opens this page;
  the header Home button, `H` or `Ctrl+H` returns to it. `F5`/`r` rescans
  the current roots, and `--ui PATH` skips the home screen and scans PATH.
- **Shell** — a `GtkWindow` with a custom `GtkHeaderBar`: Home, Back and Up
  icon buttons, a Cairo treemap-style logo mark with "Quasar" and the current
  folder name, a centred `TREEMAP` (or `HOME`) pill, and right-side icon
  buttons for Settings, Terminal, Rescan and the Allocated/Apparent toggle. Below it sit a
  horizontally scrolled breadcrumb strip, six HUD tiles (On disk, Apparent,
  Files, Folders, Errors, Scan time) and a Cairo volume meter; the body is a
  treemap drawing area beside the optional largest-items panel. A bottom
  status bar keeps the hover/folder readout, keyboard hints and the scan
  progress bar.
- **Scanning** — `start_scan` allocates a `ScanJob` (its own path copy,
  `DiskProgress` and result slot) and runs `disk_scan` on a detached pthread.
  The worker schedules `scan_done_idle` with `g_idle_add` and never touches
  GTK. Starting another scan or destroying the window sets the job's cancel
  flag and detaches it from the UI; a superseded job frees its own result when
  its idle callback notices it is no longer current. A 100 ms main-loop timer
  advances the progress bar as a determinate fraction (never
  `gtk_progress_bar_pulse`, whose activity-mode tick keeps GTK's frame clock
  running after the bar is hidden), shows progress text and writes
  `state:"scanning"` status at most every 250 ms. Completion replaces the tree, resets zoom
  history, writes `state:"idle"` status and chooses allocated weight unless
  the tree has no allocated bytes.
- **Rendering** — the treemap is drawn inside a rounded card with a small
  inset; `ensure_layout` rebuilds the core layout only when the widget size,
  current node or weight mode changes. Tiles get a rounded accent-tinted or
  monochrome gradient derived from the active theme, depth and an FNV hash of
  the name; aggregated `other files` tiles receive a clipped diagonal hatch;
  large tiles show a clipped Pango name and size/share label. The static
  layer (shell, tiles, hatching and labels) is kept in a Cairo image surface
  keyed by widget size, layout epoch, theme, weight mode, current node and
  view weight; selection and hover outlines are drawn as cheap overlays on
  top, and pointer-move redraws are coalesced to one per frame. The hover
  card reuses one Pango layout and cached font descriptions while it follows
  the pointer, clamped to the widget bounds. The largest-items panel is a
  Cairo drawing area with up to 12 rows (icon, name, size, share bar, type and
  percentage), and the volume meter paints filesystem usage with the tree's
  scanned share overlaid.
- **Icons, cursors and hover** — nodes map to symbolic icon-theme names
  (folder, image, video, audio, package, generic text) loaded with
  `gtk_icon_info_load_symbolic` and recoloured per theme into a hash cache
  keyed by name/size/colour; missing icons fall back to small vector shapes.
  The cache skips sentinel entries on destroy to avoid unref'ing a non-object.
  A pointer cursor is applied while hovering interactive tiles or panel rows.
  Hover state is shared between the treemap and panel so each cross-highlights
  the other; the bottom status line reflects the hovered node or the current
  folder.
- **Themes and settings** — an eight-entry static theme table (Black, White
  and four accent variants each) is turned into a single CSS provider for the
  window, header, buttons, breadcrumbs, HUD tiles, status bar, popover, menus
  and tooltips. `apply_theme_css` also clears the icon cache so icons are
  recoloured. The Settings popover is built at startup and anchored to its
  button; it lists theme buttons (active one highlighted), a panel checkbox,
  Header glass controls (transparency slider 0–80 step 5, blur check) and
  shortcut hints. Theme, panel and glass choices are loaded from and saved to
  `$XDG_CONFIG_HOME/atlas-disk/disk.conf` with fallbacks for legacy ids.
  When the screen is composited (RGBA visual available) and
  `header_transparency` is above 0, the window background becomes
  transparent, the title bar and `.disk-hud` strip carry the matching alpha,
  and the body (`.disk-body`), home page, status bar and Cairo surfaces stay
  opaque; without a compositor every surface stays opaque. The window requests
  an RGBA visual when composited, publishes
  `_KDE_NET_WM_BLUR_BEHIND_REGION` rectangles for the header bar and the
  visible HUD strip when `header_blur` is on, and refreshes them on window
  resize and stack page changes. `ATLAS_DISK_GLASS=1` forces the glass path
  on a non-composited test display and `ATLAS_DISK_DUMP_CSS=path` writes the
  generated CSS for verification.
- **Interaction** — motion picks the deepest rectangle under the pointer
  (accounting for the card inset) for the hover card/status line; click zooms
  to the clicked directory or the parent of a clicked file, pushing the
  previous view onto a heap history array; the panel rows do the same for
  top items. Breadcrumb buttons rebuild from the current node's ancestor chain
  and scroll to the newest crumb. Back/Up/Home/Backspace/Esc/Alt+Left and
  mouse back navigate; the toggle re-weights the layout; Rescan/F5/`r`
  restarts the scan; F9 or the Settings checkbox toggles the panel;
  Terminal/Ctrl+T resolves the current directory with `disk_node_path`, looks
  up `atlas-terminal` with `g_find_program_in_path` and spawns it through
  `g_spawn_async` with the folder as working directory (GError or a missing
  program produces a modal error dialog; the action is ignored while a scan
  job is running); q/Ctrl+Q closes.
- **Shutdown** — cancels any running scan, removes the status timer, frees
  layout/tree/history/crumb array/hover path, destroys the icon cache, drops
  cached cursors and deletes `status.json` before quitting the GTK loop.

## Tests

`tests/test_core.c` links only the core and covers helper formatting and
UTF-8/JSON escaping, bounded reads and atomic writes/mode preservation, JSON
field parsing and malformed-input rejection, scanning (hardlinks, symlinks,
top-file cap and `other files`, sorting, unreadable/missing/non-directory
roots, cancellation), treemap partition/bounds/hit-testing and weight modes,
largest-items selection (order, tie-breaks, apparent weights, max/NULL/empty
cases), `statvfs` usage helper ranges and failures, text and JSON reports,
status path/write/remove, and mesh parsing for present, no-pid, dead-pid and
malformed nodes — 227 checks.
