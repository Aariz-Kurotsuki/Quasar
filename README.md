# Quasar

Quasar is the ATLAS disk-usage treemap, built in C99 with GTK3, Cairo and
Pango.

![Quasar showing the ATLAS header, HUD stat tiles, volume meter, mono treemap, largest-items panel and a hover card for a hovered file](docs/atlas-disk.png)

Quasar walks directories itself rather than shelling out to `du`, `find` or a
desktop disk-analyzer library. The directory walker, hardlink table, JSON
helper, squarified treemap layout and Cairo renderer are its own C modules.

## What makes it different

- **Home page** — `atlas-disk --ui` with no path opens the Quasar home screen.
  Tick the locations to scan (Home, common folders that exist such as Desktop,
  Documents, Downloads, Pictures, Music, Videos and Projects, plus Root), use
  **Check all**, or add any folder with **Other folder…**. The ticked folders
  are scanned together into one treemap rooted at **Selected locations**.
  Passing a path (`atlas-disk --ui PATH`) scans that path directly. The header
  Home button, `Ctrl+H` or `H` returns to the home screen, and the home screen
  supports **Analyze** (`Enter`), checkbox toggling (`Space`) and an
  indeterminate **Check all** state.
- **ATLAS-native window** — a custom header with a Cairo treemap logo, Home,
  Back/Up,
  Allocated/Apparent mode, Rescan, Terminal and Settings icon buttons, a
  clickable breadcrumb strip, six HUD stat tiles and a volume-usage meter.
- **Own scanner, no daemon** — a single event-driven UI process (or a
  one-shot CLI). Nothing is polled or left running in the background. Scans
  fan out across a bounded pool of worker threads whose size adapts to the
  machine: online CPUs capped at four, lowered by a cgroup CPU quota, and
  capped at two on rotational disks (resolved portably per filesystem, or
  falling back to the maximum when the disk type is unknown). A tight
  `ATLAS_DISK_THREADS=1..8` override is available for tests.
- **Hardlink-safe accounting** — regular files with multiple links are counted
  once per scan by device/inode; symlinks are shown by link size and never
  followed below the root.
- **Bounded memory on huge folders** — each directory keeps its 32 largest
  files individually and folds the rest into a single `other files` tile (shown
  with a quiet diagonal hatch), so a folder with 100,000 files still renders in
  bounded memory.
- **Interactive treemap** — squarified layout painted with Cairo gradient
  tiles, a hover card (full path, on-disk and apparent size, file/dir counts,
  share of view), click a folder or any file inside it to zoom, Back/Up/Home
  history, and an Allocated/Apparent toggle that re-weights the same tree.
- **Largest-items panel** — a live list of the 12 largest folders and files
  across the current view with type icons, share bars, cross-highlighting on the
  treemap and click-to-zoom; hide or show it with F9.
- **Eight Black/White themes** — main surfaces stay pure black or white.
  Accent variants (Blue, Gold, Rose on either canvas) tint only tiles, logo,
  meter, selection and highlights; none of them colour the canvas or text.
- **Responsive scans** — scanning runs off the UI thread on a small adaptive
  worker pool with batched progress (no per-file lock contention), compact
  inline-name tree nodes sized to each directory's exact child count, Linux
  best-effort
  I/O priority so it yields the disk to other apps, and atomic cancellation;
  Rescan or F5 starts a fresh scan, and the previous result stays visible
  until the new one finishes.
- **Constellation-aware** — publishes a contract-v1 `status.json`, exposes
  sibling ATLAS nodes (Terminal, ATEX, AT-Find, Lyra, Orion) passively from
  their status files through the `--status`/`--mesh` CLI views, and opens the
  folder in view in ATLAS Terminal with one click (or `Ctrl+T`) when
  `atlas-terminal` is installed.
- **Safe by default** — validated JSON output (invalid UTF-8 escaped), bounded
  reads of sibling status files, atomic state writes, and unreadable
  subtrees/stat failures recorded as error counts instead of aborting a scan.

## Build and run

Needs a C99 compiler, `make`, `pkg-config` and GTK3 and X11 development
headers (`gtk+-3.0`, `x11`; for example `libgtk-3-dev` and `libx11-dev` on
Debian/Ubuntu). Without GTK3 the CLI still builds and `--ui` reports that
the window is unavailable.

```sh
make                  # builds ./atlas-disk
make test             # core self-tests, no display or GTK needed
./atlas-disk --help
./atlas-disk --ui ~/Projects
```

Install (binary, desktop entry, icon and menu/icon cache refresh):

```sh
sudo make install                       # system-wide (/usr/local)
make install PREFIX=$HOME/.local        # per-user, no sudo
make install DESTDIR=/tmp/pkg PREFIX=/usr  # staged packaging install
sudo make uninstall                     # remove the installed files
```

`PREFIX` (default `/usr/local`) selects the install root, `BINDIR`/`APPDIR`/
`ICONDIR` can override individual locations, and `DESTDIR` supports staging.
`update-desktop-database` and `gtk-update-icon-cache` run only for real
(non-staged) installs when those tools are available. Uninstall accepts the
same overrides.

## Usage

```sh
atlas-disk                         # text report for the current directory
atlas-disk ~/Projects --depth 2    # limit report depth (0 = summary only)
atlas-disk --top 8 /var            # children shown per directory (0 = all)
atlas-disk --json /home | jq .     # machine-readable tree
atlas-disk --ui                    # open the home screen and choose locations
atlas-disk --ui ~/Downloads        # scan ~/Downloads directly
atlas-disk --status --json         # published contract-v1 status
atlas-disk --mesh                  # sibling ATLAS nodes (text)
atlas-disk --mesh --json           # sibling ATLAS nodes (JSON)
```

Options: `--ui`, `--json`, `--depth N`, `--top N`, `--status [--json]`,
`--mesh [--json]`, `--version`, `--help`.

The text report prints allocated bytes (`st_blocks * 512`), apparent bytes
(`st_size`), file count, directory count and error count per entry, sorted by
allocated size. The JSON report contains `node`, `contract`, `version`,
`present`, `root`, totals, `elapsed_ms` and nested `children` up to `--depth`.

### Treemap controls

- **Hover** a tile to see its hover card and the status line with full path,
  sizes, file/dir counts and share of the current view. Hovering a panel row
  cross-highlights the matching tile and vice versa.
- **Click** a tile or a panel row to zoom to its folder (clicking a file zooms
  to the folder that contains it).
- **Breadcrumbs** above the HUD jump straight to any ancestor inside the
  scanned root.
- **Home screen** — the header Home button, `H` or `Ctrl+H` returns to the
  location chooser without closing the window. On the home screen, `Space`
  toggles the focused checkbox and `Enter` runs **Analyze**.
- **Back** / **Alt+Left** / mouse back button returns through zoom history;
  **Up** / **Backspace** / **Esc** goes to the parent folder inside the
  scanned root; **Home** returns to the scanned root.
- **Allocated / Apparent** switches the area weight between allocated blocks
  and apparent file size.
- **Rescan** or **F5** (or `r`) rescans the same root or the same selected
  locations, cancelling any scan in flight.
- **F9** shows or hides the largest-items panel.
- **Terminal** or **Ctrl+T** opens the folder currently in view in ATLAS
  Terminal (spawned in that folder; a clear message appears if
  `atlas-terminal` is not installed). Nothing is spawned while a scan is
  running.
- **Settings** (the gear button) opens the Appearance popover: pick one of the
  eight themes, toggle the largest-items panel, or set **Header glass** —
  a Header transparency slider (0–80% in 5% steps) and **Blur behind header
  bars**. Choices are saved to `$XDG_CONFIG_HOME/atlas-disk/disk.conf` (else
  `~/.config/atlas-disk/disk.conf`) as `theme=...`, `panel=0|1`,
  `header_transparency=0..80` and `header_blur=0|1`.

### Header glass

On a compositing window manager the title bar and the HUD strip (breadcrumbs
and stat tiles) turn translucent at the chosen transparency, and the
compositor blurs behind them when it supports
`_KDE_NET_WM_BLUR_BEHIND_REGION`. Everything else stays solid: the treemap,
the largest-items panel, the home screen, the overlays and the status bar.
Without a compositor the window ignores the glass settings and stays opaque;
settings are still saved and apply again in a composited session.
- **q** or **Ctrl+Q** closes the window.

### Themes

![Quasar in the White · Blue theme with the same hover card and accent-tinted tiles](docs/atlas-disk-white.png)

`Black` and `White` keep the canvas, cards and tiles monochrome. `Black · Blue`,
`Black · Gold`, `Black · Rose`, `White · Blue`, `White · Gold` and
`White · Rose` use the same black or white surfaces and tint only tiles, logo,
volume meter, share bars, selection outlines, active breadcrumb and hover
details with the accent hue. Legacy ids (`ice`, `blue`, `aurora`, `gold`,
`amber`, `rose`) are accepted when loading the config.

## Integration

Quasar is a node in the ATLAS constellation (contract v1) under the node id
`atlas-disk`. The user-facing name is Quasar; the binary, desktop file,
config/cache/state directories and node id remain `atlas-disk` for
compatibility.

**Publishes:** while the window is open, `<cache>/atlas-disk/status.json` is
written atomically (`ATLAS_CACHE_DIR`, else `XDG_CACHE_HOME`, else `~/.cache`):

```json
{"node":"atlas-disk","contract":1,"version":"0.4.0","present":true,"pid":1234,
 "updated":1700000000,"root":"/home/me/Projects","state":"idle","files":4510,
 "dirs":320,"disk":123456789,"size":98765432,"errors":0,"elapsed_ms":812}
```

`state` is `scanning` while a scan runs and `idle` when it finishes; live
progress is written at most four times a second. The file is removed on exit,
and `--status --json` prints it (or a `present:false` object).

**Consumes (optional):** `--mesh` reads the contract-v1 status files of
sibling nodes — ATLAS Terminal, ATEX, AT-Find, Lyra (`atlas-edit`) and Orion
(`atlas-monitor`) — from the same cache root. Dead pids, malformed JSON and wrong node ids fail
closed; AT-Find is allowed to have no pid. Nothing is polled or spawned.

**One-line hooks for other nodes:**

```sh
atlas-disk --status --json   # {"node":"atlas-disk","contract":1,...,"present":true|false}
atlas-disk --mesh --json     # {"node":"atlas-disk",...,"mesh":{...}}
```

## Limitations in 0.4.0

- Directory apparent sizes include the directory entry's own `st_size`; the
  apparent sum therefore differs slightly from the sum of file sizes.
- Allocated bytes are `st_blocks * 512` and depend on the filesystem (sparse
  files, compression and reflinks are not modelled).
- Hardlinks are counted once per scan using a device/inode set limited to
  files with `st_nlink > 1`; filesystems that reuse inode numbers across
  mounts are not specially handled.
- Only 32 files per directory are kept as individual tiles; the rest are
  aggregated, so a huge directory of equally sized files shows an `other
  files` tile rather than every name. The largest-items panel excludes those
  aggregated groups and caps at 12 entries.
- The volume meter uses `statvfs` on the filesystem containing the scanned
  root; its scanned overlay is the whole tree total, so it can look smaller
  than the filesystem "used" figure.
- The scanner is single-threaded per scan and there is no filter/exclude
  pattern or deletion action yet.
- Opening the current folder in ATLAS Terminal requires `atlas-terminal` in
  `PATH`; there are no other external actions (no file manager reveal or
  editor hand-off).
- Theme selection is manual in Settings; there is no desktop-portal auto-theme
  or per-monitor scaling preference, and the window is opaque (no backdrop
  blur).
- Tree depth is capped at 256 for scanning; layout depth is capped at 32 and
  layout rectangles at 40,000, so deeper or denser trees stop adding
  rectangles gracefully.

## Tests

`make test` builds and runs 227 core self-test checks without a display or
GTK: formatting and UTF-8/JSON escaping, bounded file reads and atomic writes,
JSON field parsing/rejection cases, scanning (hardlinks, symlinks, top-file
cap, sorting, unreadable/missing roots, cancellation), treemap partition and
hit testing, largest-items selection (best-first order, tie-breaks, apparent
weights, limits and empty/NULL cases), filesystem usage (`statvfs` ranges and
failure cases), text/JSON reports, status publishing, and mesh parsing with
malformed/dead-pid/missing-pid cases.
