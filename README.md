# SideSketch

A native Linux drawing app inspired by LazyDraw. C23 + GTK 4 + Cairo/Pango,
with an embedded local agent bridge. No browser or terminal window is needed.
Version `1.1.0-dev` expands the shared MCP and CLI catalog to 21 tools with
native Play preview controls (`start_preview`, `activate_preview_control`,
`preview_back`, `exit_preview`), explicit edit outcomes and 256 KiB expanded
byte preflight, Home/editor realized renderer reporting, opt-in rendered text
ink/font-run metrics and bounded pairwise `spacing_checks`, opt-in staged
`dry_run` + `preview_changes` previews, and format-6 persistent `card_stack`
product-card reflow, semantic `role` filtering, and bounded `shared_instance`
header geometry sharing (with Properties UI controls and clipboard v4 handling).
Version `1.0.0-dev` modernizes the build to `-std=c23` and GTK 4 (`GtkDrawingArea`,
event controllers, async `GtkAlertDialog`/`GtkFileDialog`, virtualized
`GtkListView` navigator, and Cairo fallback software rendering), adds `--renderer`
(`auto|vulkan|opengl|cairo`) CLI / `GSK_RENDERER` / `☰` menu renderer selection
with active-renderer reporting, and retains all `.ldv.json` formats, Home/Quiet UI,
screen prototypes, HTML composing, and the 17 MCP tools. Default automatic selection
(`GskVulkanRenderer`) and software `--renderer=cairo` (`GskCairoRenderer`) stay within
the 250 MB workload budget; explicit `--renderer=opengl` exceeds 250 MB on heavy
drawings (see [VALIDATION.md](VALIDATION.md)).
Version 0.6.0 adds a searchable **Objects** navigator, owned **screen frames**,
and native **clickable prototypes**. Connect objects to screens in Prototype
mode, then use Play to follow the flow. Tall screens scroll vertically; Back
restores the previous screen's scroll position. Escape restores the editor view.
See [PROTOTYPING.md](PROTOTYPING.md) for the manual and agent workflows.
Version 0.5.5 extracts navigation scheduling, paces progressive rebuilding by
displayed frames, and redraws only changed patches while sharpening. It avoids
unchanged scene scans and full-toolbar refreshes during zoom without reducing
preview sampling or changing the 32 MiB raster budget. Font-DPI changes also
invalidate cached text geometry. Measured CPU/frame/memory results and their
limits are recorded in [VALIDATION.md](VALIDATION.md).
Version 0.5.4 protects exports across file aliases, refreshes recovery backups
for every supported drawing format, reports failed recovery saves, and bounds
canvas discovery/opening with one deadline. It also adds regression gates and
explicit Linux build hardening; drawing formats and the 17 MCP tools are unchanged.
Version 0.5.3 restores settled detail after navigation pauses and expands zoom
to 0.001–800%, including Fit Drawing for widely separated content.
Version 0.5.2 adds **open_canvas** for resuming saved drawings through MCP or
the native agent CLI, preserving existing windows and live edits. **Save As**
starts in `~/Documents/SideSketch` for new drawings (respecting your configured
Documents directory), or in the drawing's current folder for project files.
Automatic saves for new drawings remain in the internal application data folder
until you choose a location with Save As.
Version 0.5.1 adds **Copy as SVG** for pasting vector artwork into Figma Design.
Version 0.5 adds native gradients, custom corners, alpha backgrounds and editable
SVG icons to agent-authored HTML/CSS pages while keeping the native canvas
and event-driven architecture. GTK, Cairo, Pango, GLib/GIO, JSON-GLib, libxml2 and
the C build tools were already installed on this machine. Nothing is downloaded
by the build; only the short-lived HTML compiler directly links libxml2.

```sh
make
make install
sidesketch
sidesketch /path/to/drawing.ldv.json
```

The application launcher entry is **SideSketch**. The installed executable
is `~/.local/bin/sidesketch`. Build artifacts are separate from the installed
app; measurements and verification are recorded in `VALIDATION.md`.

SideSketch was previously named LazyDraw Desktop. The old `lazydraw-desktop`
command remains a symlink to `sidesketch`, so existing command references keep
working without a second executable. Existing `.ldv.json` drawings still open.

## Building and checking

Launching `sidesketch` with no arguments opens the **Your drawings** Home
screen (toggleable via **Show Home on startup** in the `☰` menu); passing a
drawing path, `--new`, or opening via agent connector enters the editor canvas
directly. In the editor, both side panels start closed and the primary drawing
tools sit in a compact bottom dock (**Shapes** and **More** popovers hold
secondary shapes and actions). **Dark** / **Light** appearance switches the
workspace chrome and auto-contrasted canvas rendering without modifying any
drawing file. Use **Ctrl+\\** or **Ctrl+Shift+H** to hide all interface chrome
for canvas-only work (**Tab** or the subtle bottom-right **Show interface** pill
restores it).

The **Objects** header button (**F2** or **Ctrl+F**) opens a searchable object
and screen navigator. Search labels or IDs, select a row to select that object,
and activate a row or choose **Zoom to object** to find it on the canvas.
Groups keep their matching children together. **Properties** (**F3**) opens an
on-demand inspector for position/size, stroke, fill, gradient/radius, typography,
frame actions, and prototype click links without opening automatically on canvas
selection; closing either panel releases its dynamic rows and listeners, and
windows narrower than `740 px` keep at most one side panel open at a time.

**Screens** (inside the Objects panel's **Screens** tab) creates named screen
frames with custom dimensions or Phone/Desktop presets. **Frame selection**
wraps existing artwork; **Move selection to screen** assigns it explicitly.
Moving a frame carries its contents, while resizing changes the boundary without
scaling them. Objects dropped between frames move into the destination screen;
existing groups stay together. Frame names are editable by double-clicking.
**Unframe** keeps the artwork; deleting a frame deletes its contents. All of
these edits support undo. Screens and click interactions require drawing format
5; older formats remain readable, and ordinary drawings retain their existing
format. Contents clip to their frame in both the canvas and exports.

In **Prototype** mode (or the **Properties** prototype section for a selected
screen object), select an object inside a screen and drag its blue dot to
another screen, or choose **Click interaction…** to set navigation, Back, or
remove the interaction. **Set starting screen** marks a selected frame (or the
selected object's screen). **Play** starts the selected frame, otherwise the
marked start or the first screen. Preview fits the width without enlarging
above 100%; scroll tall screens with the wheel, scrollbar, or navigation keys.
Back/Backspace restores the previous screen and scroll, R restarts, and Escape
exits. Editing and external camera changes return BUSY during playback; reading,
saving and static exports remain available. No browser, JavaScript, form logic,
animation, or interactive website export is included.

Supported build target: Linux with GCC or Clang (`-std=c23`), GNU make,
pkg-config, GTK 4 (`gtk4`, validated on `4.24.1`), Pango/Cairo, GLib/GIO
(including `gio-unix`), JSON-GLib and libxml2 development packages. Tests also
need Python 3 and installed fonts. The pinned CI workflow
(`.github/workflows/check.yml`) uses Arch Linux (`gcc clang make pkgconf python gtk4 json-glib libxml2 ttf-dejavu`) against `2026/11/14` archives (`gtk4 1:4.24.1-1`, `gcc 16.2.1`, `clang 23.1.5`). Graphics backend precedence is CLI `--renderer=auto|vulkan|opengl|cairo` > `GSK_RENDERER` env > saved setting > GTK default (`vulkan` on GPU systems). On systems without working GPU acceleration, launch with `sidesketch --renderer=cairo`. This is the tested dependency recipe, not a promise of support for older library versions or other operating systems.

```sh
make -j2
make check-headless  # core, file I/O, protocol, discovery and HTML compiler
make check           # complete normal suite; needs a working desktop display
GSK_RENDERER=cairo make -j2 check-sanitize  # address/undefined/float-cast-overflow checks; display required
make check-clients   # optional: installed Codex/Hermes/OpenCode host adapters
```

Desktop suites run sequentially because they share focus. Resource benchmarks
and experimental 20k-object builds are optional, outside these regression gates.
`tests/eval_gtk4.py` runs matched alternating cohorts comparing frozen GTK 3
(`5007220`) against GTK 4 (`gtk4_editor_vulkan`, `gtk4_editor_gl`, `gtk4_editor_cairo`)
using shared canonical camera checkpoints, separate RAM vs DRM/GTT/VRAM GPU
counters, and complete-stage vs draw-callback timing. `tests/cpu_navigation.py`
is preserved alongside it for single-tree baselines. Neither alters the user's live window.
Default flags enable format warnings, stack protection, fortification, RELRO and
immediate symbol binding. Standard `CC`, `CPPFLAGS`, `CFLAGS`, `LDFLAGS` and
`LDLIBS` variables are supported; `HARDENING_CFLAGS`/`HARDENING_LDFLAGS` can be
overridden for toolchains that need different flags. Sanitizer leak checks stay
enabled for headless code; GUI runs suppress toolkit-global leak reporting.

Some C helpers deliberately support testing and compatibility: `render_stats`,
`scene_cache_warm` and cache-byte accessors expose render diagnostics, while
`export_image` wraps the options-based export API for existing callers and tests.
Their absence from ordinary UI call sites does not make them unused code.

## Agent tools (MCP)

`sidesketch mcp` exposes local typed tools to Codex, Claude Code, Hermes, and
OpenCode. Agents can discover/open canvases, inspect inline PNGs and measured text,
apply revision-protected edits, arrange rows/columns/grids, align/distribute items,
share style patches, and compose button/input/card recipes from editable shapes.
The same operations are available through the CLI, with schemas from
`sidesketch bridge tools`. See [MCP.md](MCP.md) for setup, tool arguments, and limits.
The adapter runs only while a host is connected; it initializes no GTK window and
adds no runtime libraries or network listener. `sidesketch --new NAME` opens a
separate empty drawing without reopening the last document.

Agents can also use `compose_html` to turn a supported HTML/CSS document into
editable native objects. Source stays with the drawing; canvas revisions pause
HTML replacement so an agent cannot silently overwrite them. There is no browser,
JavaScript, code editor or background file watcher. See [HTML.md](HTML.md) for the
supported `native-2` profile (with preserved `native-1` pages), examples, limits and CLI fallback. The small compiler
at `~/.local/libexec/sidesketch-html` runs only during a composition request.
The [0.5 validation](VALIDATION.md) and [raw results](visual-results.json) include
matched native/HTML runs at 10k and experimental 20k objects.

The portable [SideSketch skill](skills/sidesketch/SKILL.md) teaches agents to open
a visible canvas, compose editable diagrams and wireframes, and review spacing,
text, and connectors before saving. To install it for Codex from this checkout:

```sh
mkdir -p "${CODEX_HOME:-$HOME/.codex}/skills"
ln -s "$PWD/skills/sidesketch" "${CODEX_HOME:-$HOME/.codex}/skills/sidesketch"
```

Run those commands from the repository root. Keep the checkout at that path;
the symlink follows its updates. If the destination already exists, inspect it
instead of replacing it. Invoke `$sidesketch` or ask to use SideSketch. Matching
requests can select it automatically; if it does not appear, restart Codex.

## Drawing

The top-right arrow button hides or restores the floating toolbar; **Ctrl+\**
also toggles it while the canvas or toolbar has focus. SideSketch remembers the
choice. The button remains available in fullscreen. Narrow windows also offer
Export in the file menu.

The floating toolbar keeps the canvas open. Select **Shapes** for rectangle,
rounded rectangle, ellipse, triangle, diamond, and hexagon. Other tools are Select,
Circle, Arrow, Line, Pen, Text, and Erase. Narrow windows use compact icon controls;
tooltips and Help in the file menu remain available.

- `V R C A L P T E`: select, rectangle, ellipse, arrow, line, pen, text, erase.
- Drag to draw; hold Shift for a square/circle or a constrained line.
- Select and drag objects; drag corner handles to resize. Shift-click extends
  the selection; drag empty canvas for a selection rectangle.
- Double-click a shape or press Enter on a selected shape to edit its label.
  The Text tool creates standalone text on empty canvas.
- Arrows/lines started and finished on shapes attach and follow their movement.
  Press `F` during drawing to toggle a simple elbow route.
- Erase removes whole objects or whole freehand strokes.
- Appearance opens for selected objects: outline colors, empty/tinted fill,
  1/2/4-pixel outlines, solid/dashed lines. **Text and fill…** adds system font
  family, size, weight, alignment, padding, line height, label color, and fill
  opacity (0–1, including solid fills). No fonts are bundled or downloaded.
- Labels wrap at word boundaries and shrink to at least 10 points when needed.
  An orange corner marks remaining overflow; labels are never silently ellipsized.
  Standalone text uses measured bounds, including multiline clipboard text.
- **Shared history…** shows original transaction authors, timestamps, revision
  ranges, and retained storage. Undo/redo still follows one chronological history.
- `Ctrl+C/X/V`: copy/cut/paste objects. Plain text can also be pasted.
- `Ctrl+Shift+C`: **Copy as SVG** for Figma Design; also available in the main menu.
  Labels become vector outlines. Ordinary object copy/paste stays available.
- `Ctrl+D`: duplicate; `Ctrl+G` / `Ctrl+Shift+G`: group/ungroup selection.
- Delete removes selected objects; arrows nudge by one unit (Shift: ten units).
- `Ctrl+Z`, `Ctrl+Shift+Z` or `Ctrl+Y`: shared chronological undo/redo.
- Space+drag or middle drag: pan. Wheel: pan; Shift+wheel: horizontal pan.
- Ctrl+wheel or `+`/`-`: pointer/center anchored zoom from 0.001–800%.
  `0`: 100%; `1`: fit drawing. Bottom controls offer the same functions.
- `Ctrl+N/O/S/E`: new, open, save, export. `Ctrl+Shift+S`: Save as.
- Escape cancels the current gesture or deselects. `?` opens Help.

Undo retains up to 100 transactions or 8 MiB of compact object deltas. Each
gesture or agent batch is one shared step. The undo button tooltip identifies
the author. A transaction exceeding that storage budget is rejected without
changing the drawing. History is in memory and is not saved in the document.

## Files and recovery

Editable drawings use versioned JSON in `.ldv.json` files. The editor reads
formats 1–6: basic styles use format 2, native-1 HTML source uses format 3,
native-2 pages or new paint/vector properties use format 4, screen frames and
prototype links use format 5, and semantic `role` fields or persistent
`card_stack` / `shared_instance` layouts use format 6. Drawings without newer
features remain at their minimum required format (1–5). Copy as SVG does not
change the drawing format. Opening alone does not rewrite a file.
Default style values are omitted from JSON to reduce memory and storage use.
The object array is ordered back to front and stores stable IDs, revisions, geometry,
labels, colors, fill, stroke style, group IDs, roles, layout metadata, and
connector endpoints.
Coordinates are world coordinates; zoom and panning never alter them.

- Drawings: `${XDG_DATA_HOME:-~/.local/share}/lazydraw-desktop/drawings/`.
- Settings: `${XDG_CONFIG_HOME:-~/.config}/lazydraw-desktop/settings.json`.
- Autosave: 500 ms after a committed edit, plus on close and document switch.
- Edits and saves enforce the same 32 MiB serialized-document limit as the loader.
  Oversized edits leave the drawing and its existing save/backup unchanged.
- Save as can recover a dirty drawing even when its original location is unwritable.
  When a newly created internal draft (identified by its sibling `.draft`
  ownership marker) is first saved to a chosen location with **Save As**,
  SideSketch removes the leftover internal draft, its matching backup files
  (`.bak`, `.v6.bak`, `.pre-v6.bak`), and its `.draft` marker only after the
  destination file is durably saved.
  Saving a duplicate (**Duplicate…**), running **Save As** on an existing named
  drawing, or saving over the same path leaves existing source files intact;
  unmarked legacy files, aliases, and replaced files are never removed.
  If cleanup cannot restore a held file, the nonfatal error dialog lists its
  original path and recovery location. Retained files use self-describing
  `.sidesketch-claim-<uuid>--<original filename>.held` names and stay out of Home.
  After fixing the reported filesystem problem, move a recovery file back only
  when its original path is free; keep any newer file already at that path.
- Each save uses a durable temporary file and atomic rename with file and
  parent-directory synchronization before reporting success. A failure after
  replacement reports uncertain durability and leaves the document dirty.
  - **Formats 1–5:** saves retain one `<path>.bak` copy of the previous
    successful JSON save.
  - **Format 6 upgrades and repeated saves:** to prevent an unchanged older
    SideSketch (`1.0.x`) binary from auto-recovering a format 1–5 `.bak` over a
    format-6 drawing, upgrading a format 1–5 file to format 6 writes the
    pre-upgrade format 1–5 bytes durably to `<path>.pre-v6.bak` and unlinks
    `<path>.bak` (with directory sync) **before** atomically committing the
    format-6 file. Subsequent format-6 saves rotate the previous format-6 copy
    into `<path>.v6.bak`. A backup from a newer SideSketch format stays in its
    original slot. Saves archive the copy that would have used that slot.
  - **Explicit rollback to 1.0.x:** copy `<path>.pre-v6.bak` to a new
    `.ldv.json` path (or restore it over `<path>`) to reopen the pre-upgrade
    format 1–5 drawing in an older SideSketch release.
  - **Corrupt vs. newer-version files:** if a supported file is unreadable or
    corrupt, startup and Open recover the newest valid backup across
    `.v6.bak`, `.bak`, and `.pre-v6.bak`: revision numbers order backups of the
    same document ID, and backup timestamps (with `.bak > .v6.bak > .pre-v6.bak`
    recency tie-breaking) order backups across different document IDs left by
    Save As replacements. Format-6 `.bak` migration validates the full drawing
    before replacing a rollback copy. Save and recovery archive a backup that
    would otherwise be discarded in favor of a different drawing. Archives use
    `<path>.bak.preserved`, `<path>.bak.preserved-2`, and further unused numbered
    names. To open an archive, copy it to a new `.ldv.json` path. Startup recovery
    checks only the three active backup slots listed above.
    If the restored file cannot be saved, its contents remain open as dirty data
    for retry or Save As. Valid drawings using any newer integer format version
    (`> 6`, with no arbitrary upper cap) check their document version before
    shape-level validation, returning `UNSUPPORTED_VERSION` with upgrade
    guidance even when unfamiliar shapes or fields are present, and never
    trigger startup or explicit recovery, leaving both the newer drawing and all
    backups untouched.
- File exports protect the editable source across path aliases and use unique
  temporary files in a pinned destination directory.
- The last document is reopened automatically. Document locks prevent two
  processes from editing the same file. `.lock` files are small persistent lock
  markers; the actual lock is released when the process exits.

Storage retains the previous directory names to preserve drawings and settings
without moving or duplicating them. The live socket directory is `sidesketch`.

Existing terminal LazyDraw drawings and configuration are separate. Importing
`.ld.json` character drawings is not part of this release.

## Export

To paste a diagram into **Figma Design**, select its objects and choose
**Copy as SVG** (Ctrl+Shift+C), then paste into the Figma canvas. It copies only
the selection, with transparent background and automatic label colors chosen for
a light canvas. Explicit colors, gradients, opacity, arrow geometry and stacking
are preserved. Labels are outlined vectors, so edit wording in SideSketch and
copy again. Connectors become artwork rather than Figma-connected diagram nodes.
This is vector transfer, not Figma components, auto-layout, or a `.fig` exporter.

SVG and native clipboard payloads are each limited to 4 MiB (8 MiB combined).
Both clipboard types share their buffers across requests and are released when
replaced. SVG is generated only on demand, using per-object ink measurements;
there is no additional persistent rendering cache. Native data also lets you
paste back into SideSketch. Empty/busy selections, oversized payloads and render
failures leave the old clipboard intact. Selections requiring image/pattern
fallbacks, including some color-font glyphs, are rejected to keep vector copy
predictable. Use a different font or selection if that message appears.

The existing SVG file export remains useful for drag-and-drop import into Figma.
The direct clipboard workflow targets Figma Design; FigJam is outside this release.

The dialog opens with format, scope, and a preview. Expand **Advanced** for
background, title, legend, frame, and format-specific settings. On small screens,
the content scrolls while Cancel, Copy text, and Export stay visible.

The Export dialog supports SVG, PNG, and text. SVG stays vector; PNG supports
1×/2× resolution and transparent/canvas backgrounds. PNG exports downscale to
24 megapixels and a maximum side of 16,384 pixels. PNGs render and encode in
64-row strips instead of allocating a whole-document bitmap. This uses the zlib
library already linked by the app.
The actual exported PNG dimensions are reported. Canvas background is the default;
transparent output is explicit. Choose dark/light themes, whole drawing, selection,
or current viewport, plus optional title, frame, and legend. The preview shares
the export renderer. Exports cannot overwrite the current editable drawing.

Text export offers an actual preview, Copy text, save, ASCII/Unicode lines,
40–240 columns (default 100), Markdown fencing, and all LazyDraw comment wrappers.
Curves and freehand strokes become character approximations; color, fill,
dashing, and line thickness do not carry over. Labels and connections are
preserved where the selected grid resolution permits. Output is capped at one
million cells. Export never replaces the editable document.

An unopened file can also be exported without starting the UI:

```sh
sidesketch export drawing.ldv.json --format svg --output drawing.svg
sidesketch export drawing.ldv.json --format png --output drawing.png
sidesketch export drawing.ldv.json --format text --output drawing.md --fenced
```

Offline export observes the document lock; use the UI or `bridge export` for an
open document. Use `sidesketch export --help` for background/theme, region, object,
annotation, and text options. Text wrappers are listed in `BRIDGE.md`.

## Live agent bridge

Agents interact with the same document as the native UI. They read structured
objects and separate gesture previews rather than screenshots, and can create,
move, resize, connect, group, style, and delete objects. The app contains the
event-driven socket server; no extra persistent process or AI model is started.

```sh
sidesketch bridge list
sidesketch bridge state
sidesketch bridge find --label question
sidesketch bridge watch
sidesketch bridge apply --actor assistant <<'JSON'
{"op":"create","shape":{"id":"question","type":"ellipse","x":300,"y":200,"w":160,"h":160,"label":"Question","stroke":"#83baff","fill":"#83baff"}}
JSON
```

Use `--session ID` when multiple windows are running. `--reveal` fits changes into
view when you are not in an active gesture; the default preserves the user's
viewport. `--delay MS` spaces streamed commands. Other methods include undo/redo,
explicit save, live export/render, history,
validation, viewport framing, and temporary highlighting.
Use `--compact` for small acknowledgments, `state --limit N --offset N` for pages,
and `--facts` for actual text dimensions, effective font size, and overflow.
Pretty-printed JSON and JSONL are both accepted. See `BRIDGE.md` for pinned
pagination, conflicts, subscription ordering, and examples.

Large canvases retain pixels only for the visible viewport, with a **32 MiB
combined raster-buffer budget**. Moving previews normally use one quarter of the native
resolution in each dimension (one sixteenth of the pixels). Shapes and labels
are painted together so they stay aligned. Panning shifts existing pixels;
rapid zooming keeps a world-anchored preview while newly exposed areas fill.
Missing regions are built in resumable 512-pixel work patches, with a
1.5 ms work budget during navigation and 4 ms afterward (individual Cairo/Pango
operations can overrun those soft deadlines). Settled refinement begins after
100 ms without view input. Previews sharpen at rest at ordinary zoom. At 20%
zoom or below, a lighter overview uses half the native resolution in each
dimension, with recognizable shapes and connectors. Normal resolution returns
at 25% zoom. Unreadably small labels hide below a projected 5-pixel font size
and return at 6 pixels; standalone text shows subtle placement bars. Large
readable headings remain visible. These display changes do not alter the drawing,
selection, exported images, agent renders, or text facts. Old previews, unfinished
patches, the grid, and moving-selection overlays share the same raster budget.
Very large backing stores reduce resolution to fit that budget. Offscreen
pixels are not retained or prewarmed; discarded viewport buffers return directly
to the OS. There is no permanent redraw loop. A spatial index speeds up picking;
edits and undo retain only changed object copies. Frozen snapshots share immutable
encoded object segments; autosave writes them in the background, while
explicit save and close wait for the latest drawing to reach disk. The first
view of uncached content can take longer. Native window icons avoid SVG decoder
helper processes. Repeated strings and cloned properties share reference-counted
storage. Loading discards temporary object trees incrementally, and large state
replies send immutable segments through a bounded nonblocking queue. Serialized
objects retain compact exact snapshots rather than duplicate object structures.
See [validation measurements](VALIDATION.md) for
whole-process RAM; the raster budget is only one part of total memory use.

## Checks

```sh
make check                      # core, native UI, integration (sequential)
make check-headless             # no display required
GSK_RENDERER=cairo make check-sanitize  # address/undefined/float-cast-overflow checks
make test                       # document/geometry/storage/export tests
make test-ui                    # actual native interactions; existing display
python3 tests/eval_gtk4.py --help # GTK3 vs GTK4 alternating cohort harness
python3 tests/integration.py     # real sockets, CLI, sessions, watch/reconnect
python3 tests/html.py            # compiler, source persistence and cancellation
python3 tests/resources.py       # small baseline: 1000 shapes and a long stroke
python3 tests/usage_resources.py DRAWING --output build/usage.json
make build/test-large-scene build/test-fullscreen build/test-fullscreen-ui build/test-navigation-ui
build/test-large-scene DRAWING   # warm rendering, picking, and edit benchmark
build/test-fullscreen DRAWING    # half-width/fullscreen at 1×/2× rendering scale
python3 tests/fullscreen_ui.py DRAWING --output build/fullscreen-ui.json
SIDESKETCH_FULLSCREEN_BIN=build/test-navigation-ui python3 tests/fullscreen_ui.py DRAWING --output build/navigation-ui.json
# Optional --x X --y Y --zoom Z selects the navigation benchmark's starting view.
python3 tests/large_scene_ui.py DRAWING --binary build/sidesketch --output build/large-ui.json
make build/test-dialog-resources build/test-font-resources
python3 tests/dialog_resources.py DRAWING --output build/dialogs.json
build/test-font-resources DRAWING # test-only font-cache allocation diagnostic
# Capacity study: real drawing plus exact 10k/20k copies, three repeats.
make build/test-navigation-ui build/sidesketch-stress20k build/test-navigation-stress20k build/test-stress20k
build/test-stress20k -p /storage/object-count-limit
python3 tests/stress.py DRAWING --output build/stress-study.json --resume
make build/test-html-resource build/test-html-resource20k
python3 tests/html_resources.py DRAWING --output build/html-study.json --resume
```

UI/socket/resource checks use temporary configuration and document directories.
They open temporary native windows and close them afterward. Python is used for
development checks only; the installed app and bridge CLI are native binaries.

The normal editor remains limited to **10,000 objects**. The separately named
`stress20k` binaries allow 20,000 objects only for development measurements;
`make install` never installs them. Other request, command, history, raster and
document-byte limits stay the same. The capacity study preserves its input,
checks exact counts through paginated/full state and save/reopen, and measures
both distributed and overlapping copies of the real drawing. It records failed
budgets and partial stages rather than treating completion as a performance pass.
Use a representative private drawing; cloned content does not cover every font,
geometry or document layout. See [validation](VALIDATION.md) and the
[capacity results](stress-results.json) for measured limits and failed budgets.

This release focuses on local drawing and collaboration. It has no cloud
accounts, image embedding, rotation tools, advanced layer editor, or plugin runtime.

Third-party source adaptations and notices: [THIRD_PARTY.md](THIRD_PARTY.md).
