# ATLAS Disk

A small, fast disk-usage treemap for the ATLAS desktop, written from scratch in
C99 with only GTK3, Cairo and Pango for the window.

![ATLAS Disk showing a coloured treemap with a hovered file and its path, sizes and share of the view](docs/atlas-disk.png)

ATLAS Disk does not call `du`, `find` or any desktop disk-analyzer library. The
directory walker, hardlink table, JSON helper, squarified treemap layout and
Cairo renderer are its own, in a few thousand lines of readable C.

## What makes it different

- **Own scanner, no daemon** — a single event-driven UI process (or a
  one-shot CLI). Nothing is polled or left running in the background.
- **Hardlink-safe accounting** — regular files with multiple links are counted
  once per scan by device/inode; symlinks are shown by link size and never
  followed below the root.
- **Bounded memory on huge folders** — each directory keeps its 32 largest
  files individually and folds the rest into a single `other files` tile, so a
  folder with 100,000 files still renders in bounded memory.
- **Interactive treemap** — squarified layout painted with Cairo, hover
  details (path, on-disk and apparent size, file/dir counts, share of view),
  click a folder or any file inside it to zoom, Back/Up history, and an
  Allocated/Apparent toggle that re-weights the same tree.
- **Responsive scans** — scanning runs in a worker thread with atomic
  cancellation; Rescan or F5 starts a fresh scan, and the previous result
  stays visible until the new one finishes.
- **Constellation-aware** — publishes a contract-v1 `status.json`, exposes
  sibling ATLAS nodes (Terminal, ATEX, AT-Find, Edit, Monitor) passively from
  their status files through the `--status`/`--mesh` CLI views, and opens the
  folder in view in ATLAS Terminal with one click (or `Ctrl+T`) when
  `atlas-terminal` is installed.
- **Safe by default** — validated JSON output (invalid UTF-8 escaped), bounded
  reads of sibling status files, atomic state writes, and unreadable
  subtrees/stat failures recorded as error counts instead of aborting a scan.

## Build and run

Needs a C99 compiler, `make`, `pkg-config` and GTK3 development headers
(`gtk+-3.0`). Without GTK3 the CLI still builds and `--ui` reports that the
window is unavailable.

```sh
make                  # builds ./atlas-disk
make test             # core self-tests, no display or GTK needed
./atlas-disk --help
./atlas-disk --ui ~/Projects
sudo make install     # /usr/local/bin/atlas-disk, desktop entry and icon
```

## Usage

```sh
atlas-disk                         # text report for the current directory
atlas-disk ~/Projects --depth 2    # limit report depth (0 = summary only)
atlas-disk --top 8 /var            # children shown per directory (0 = all)
atlas-disk --json /home | jq .     # machine-readable tree
atlas-disk --ui ~/Downloads        # open the treemap window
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

- **Hover** a tile to see its full path, sizes and share of the current view.
- **Click** a tile to zoom to its folder (clicking a file zooms to the folder
  that contains it).
- **Back** / **Alt+Left** / mouse back button returns through zoom history;
  **Up** / **Backspace** / **Esc** goes to the parent folder inside the
  scanned root.
- **Allocated / Apparent** switches the area weight between allocated blocks
  and apparent file size.
- **Rescan** or **F5** rescans the same root (cancelling any scan in flight).
- **Terminal** or **Ctrl+T** opens the folder currently in view in ATLAS
  Terminal (spawned in that folder; a clear message appears if
  `atlas-terminal` is not installed). Nothing is spawned while a scan is
  running.
- **q** or **Ctrl+Q** closes the window.

## Integration

ATLAS Disk is a node in the ATLAS constellation (contract v1).

**Publishes:** while the window is open, `<cache>/atlas-disk/status.json` is
written atomically (`ATLAS_CACHE_DIR`, else `XDG_CACHE_HOME`, else `~/.cache`):

```json
{"node":"atlas-disk","contract":1,"version":"0.2.0","present":true,"pid":1234,
 "updated":1700000000,"root":"/home/me/Projects","state":"idle","files":4510,
 "dirs":320,"disk":123456789,"size":98765432,"errors":0,"elapsed_ms":812}
```

`state` is `scanning` while a scan runs and `idle` when it finishes; live
progress is written at most four times a second. The file is removed on exit,
and `--status --json` prints it (or a `present:false` object).

**Consumes (optional):** `--mesh` reads the contract-v1 status files of
sibling nodes — ATLAS Terminal, ATEX, AT-Find, ATLAS Edit and ATLAS Monitor
— from the same cache root. Dead pids, malformed JSON and wrong node ids fail
closed; AT-Find is allowed to have no pid. Nothing is polled or spawned.

**One-line hooks for other nodes:**

```sh
atlas-disk --status --json   # {"node":"atlas-disk","contract":1,...,"present":true|false}
atlas-disk --mesh --json     # {"node":"atlas-disk",...,"mesh":{...}}
```

## Limitations in 0.2.0

- Directory apparent sizes include the directory entry's own `st_size`; the
  apparent sum therefore differs slightly from the sum of file sizes.
- Allocated bytes are `st_blocks * 512` and depend on the filesystem (sparse
  files, compression and reflinks are not modelled).
- Hardlinks are counted once per scan using a device/inode set limited to
  files with `st_nlink > 1`; filesystems that reuse inode numbers across
  mounts are not specially handled.
- Only 32 files per directory are kept as individual tiles; the rest are
  aggregated, so a huge directory of equally sized files shows an `other
  files` tile rather than every name.
- The scanner is single-threaded per scan and there is no filter/exclude
  pattern or deletion action yet.
- Opening the current folder in ATLAS Terminal requires `atlas-terminal` in
  `PATH`; there are no other external actions (no file manager reveal or
  editor hand-off).
- Tree depth is capped at 256 and layout rectangles at 40,000; deeper or
  denser trees stop adding rectangles gracefully.

## Tests

`make test` builds and runs the core self-tests without a display or GTK:
formatting and UTF-8/JSON escaping, bounded file reads and atomic writes,
JSON field parsing/rejection cases, scanning (hardlinks, symlinks, top-file
cap, sorting, unreadable/missing roots, cancellation), treemap partition and
hit testing, text/JSON reports, status publishing, and mesh parsing with
malformed/dead-pid/missing-pid cases.
