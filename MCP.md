# SideSketch MCP (1.1)

SideSketch 1.1 expands the shared MCP and `bridge agent` catalog to **21 tools**
(retaining all 17 existing tools and signatures, plus 4 native Play preview
controls: `start_preview`, `activate_preview_control`, `preview_back`,
`exit_preview`). Ordinary edit tools now report explicit `outcome`
(`validated`/`no_change`/`applied`), committed `created_count` / `updated_count`
/ `deleted_count`, `metadata_only`, and dry-run `expanded_bytes` /
`command_count` preflight metrics (`EXPANDED_SIZE_LIMIT` above 256 KiB).
`inspect_canvas` adds opt-in `include_text_metrics` (`line_count`, world
`text_ink`, `requested_font`, `resolved_fonts`, `font_runs`), bounded
`spacing_checks` (max 100 pairs), exact `role` filtering, and
`inherited_geometry` reporting. `apply_edits` adds opt-in `preview_changes`
(`dry_run: true` only) and the typed `layout` command (`card_stack` and
`shared_instance`, drawing format 6). See [PROTOTYPING.md](PROTOTYPING.md),
[BRIDGE.md](BRIDGE.md), and
[skills/sidesketch/references/layout.md](skills/sidesketch/references/layout.md).

`inspect_canvas`/`focus_canvas` support `frame` scopes, and composition recipes
accept `screen`. State includes `mode` (`editor` or `preview`),
`active_screen`, `preview_revision`, `can_go_back`, and `prototype_editing`.
During playback, document mutations and camera changes return BUSY; inspection,
history, saving, static exports, and preview controls remain available.

SideSketch exposes local tools through `sidesketch mcp`. The executable speaks
JSON-RPC on stdin/stdout and uses the existing private Unix-socket bridge to the
editor. No browser, HTTP listener, Python/Node runtime, model, or extra library is
required. The adapter runs only while its agent host is connected; canvas windows
remain independent of that connection.

Supported protocol revisions: modern `2026-07-28` (`server/discover` and
per-request metadata), and legacy `2025-11-25` / `2025-06-18` (`initialize`, then
`notifications/initialized`). Tools are listed in a deterministic order with
argument schemas, examples, and read/write annotations. A plain local coding
agent can retrieve the same schemas with `sidesketch bridge tools`.

## Connect an agent host

Build and install first (`make`, `make install`). Use the absolute executable path
so launchers do not depend on a shell's PATH. The following are local stdio setups:

```sh
codex mcp add sidesketch -- "$HOME/.local/bin/sidesketch" mcp
hermes mcp add sidesketch --command "$HOME/.local/bin/sidesketch" --args mcp
opencode mcp add --global sidesketch -- "$HOME/.local/bin/sidesketch" mcp
claude mcp add --transport stdio --scope user sidesketch -- "$HOME/.local/bin/sidesketch" mcp
```

Reconnect/restart the host's MCP connection after setup or upgrading SideSketch.
The installed OpenCode 2 CLI stores entries under `mcp.servers`; use its native
add command instead of copying an older flat `mcp` example. If the service has not
loaded a newly added server, run `opencode reload`, then
`opencode api post /api/experimental/mcp/sidesketch/connect --data '{}'`.
Servers need access to the same desktop user and `XDG_RUNTIME_DIR` as the editor.
The model may run in the cloud while the host and adapter run locally. A cloud
container on another machine cannot use this local connection directly.

A Claude Code-style JSON server entry is shown below. Other clients have
different configuration structures; prefer their native add commands above.

```json
{"sidesketch":{"command":"/absolute/path/to/sidesketch","args":["mcp"]}}
```

The adapter can discover tools without a display or an open canvas. Creating a
window requires desktop access. HTML composition requires a 0.4 editor and the
updated adapter catalog. Existing running windows remain on their loaded version;
preserve the user's session and use a separate new canvas when testing an upgrade.

## Agent workflow

For design guidance and visible-window startup, use the portable
[SideSketch skill](skills/sidesketch/SKILL.md). It includes diagram and UI-wireframe
guides and a native CLI fallback. Codex can use it explicitly as `$sidesketch` or
select it for matching requests when installed with implicit invocation enabled.

1. Call `list_canvases`, `create_canvas` for a separate empty drawing, or
   `open_canvas` with an absolute path to resume a saved drawing (0.5.2+).
2. Copy the returned `canvas` object into subsequent tool calls. It contains
   `session`, `document`, `generation`, and `revision`.
3. Inspect the intended canvas, then compose or edit in atomic batches.
4. Check returned images and overflow warnings. Inspect individual objects,
   groups, or regions when a whole drawing is too small to read.
5. Use the returned canvas reference for the next mutation. On conflicts, inspect
   again and reconsider the edit. Save/export when needed.

Mutations pin the whole document revision. They never silently rebase onto a
human edit. Inspection at offset zero refreshes a stale revision; subsequent
pages require the pinned revision and stop with `CONFLICT` if it changes.
Images and measured facts are captured with the committed result in one editor
callback. Human selection, tool, pan, and zoom are preserved; `focus_canvas` is
an explicit navigation operation. Every edit/helper batch is one shared undo step.
Undo remains chronological across authors, so inspect history before using it.

| Tool | Purpose |
|---|---|
| `list_canvases` | Discover sessions, document identities and editor versions |
| `create_canvas` | Open a separate empty canvas, preserving other windows |
| `open_canvas` | Open an existing absolute drawing path, or reuse its live canvas |
| `inspect_canvas` | Read objects, text/font-run metrics, spacing checks, role filters, group bounds and a PNG |
| `apply_edits` | Batch native create/update/move/resize/connect/group/reorder/delete/unframe/layout commands, with optional `dry_run` + `preview_changes` |
| `compose` | Create primitives and recipes with an optional row/column/grid layout |
| `compose_html` | Generate/update native objects from saved native-2 HTML/CSS; canvas revisions pause replacement |
| `inspect_html` | Read one page's saved source, element mapping and paused state |
| `detach_html` | Keep native objects and remove their source association, undoably |
| `arrange` | Arrange existing objects/groups without resizing them |
| `style` | Apply a shared visual patch to objects/groups |
| `get_history` | Read retained history and optionally bounded diffs |
| `undo`, `redo` | Undo/redo one shared transaction |
| `save_canvas` | Save the editable `.ldv.json` document durably |
| `export_canvas` | Export SVG, PNG or text to an explicit path |
| `focus_canvas` | Deliberately frame the document, object, group, viewport or region |
| `start_preview` | Enter native Play at an explicit `frame_id` or the default starting screen |
| `activate_preview_control` | Activate an authored `navigate`/`back` control on the active Play screen (checked by `preview_revision`) |
| `preview_back` | Go back in native Play history, restoring scroll (checked by `preview_revision`) |
| `exit_preview` | Leave native Play and restore editor camera, selection, and chrome (checked by `preview_revision`) |

### Opening saved drawings

Call `open_canvas` with `{"path":"/absolute/path/drawing.ldv.json"}`. It returns
`canvas`, `pid`, `name`, resolved `path`, and `reused`. A symlink resolves to its
target. When that exact file is already open, `reused:true` returns the live
session, retaining unsaved edits and the human viewport. Otherwise a separate
visible editor opens. Inspect the returned reference before editing; normal
revision protection applies. A newly opened file starts fresh in-memory undo
history, because undo history is not persisted in the drawing.

The file must exist and be readable by the connector, which also needs desktop
access. It uses the normal native loader, format/object/size limits and file
locks. It does not create missing documents, restore backups, overwrite the
source, or fall back to an empty canvas on failure. Error codes include
`FILE_NOT_FOUND`, `FILE_ACCESS`, `LOAD_FAILED`, `LOCKED`, `DISPLAY_UNAVAILABLE`,
`STARTUP_FAILED`, `CANCELLED`, and `TIMEOUT`. One ten-second client deadline covers discovery and startup readiness;
after cancellation or timeout, discover canvases before retrying because the
editor may still finish opening. Access comes from the local connector's
existing permissions, not from a sandbox bypass.

Scopes use `{"kind":"document"}`, `{"kind":"viewport"}`,
`{"kind":"object","id":"submit"}`, `{"kind":"group","id":"email"}`, or
`{"kind":"region","x":0,"y":0,"w":800,"h":600}`. Region previews/exports
include all overlapping canvas content. Object/group scopes crop to their bounds
with 24 units of context. Group bounds include every member of that group.
HTML pages additionally support `{"kind":"html_page","id":"PAGE_ID"}` for
inspection, export bounds and framing. Page ownership is independent of flat groups.

HTML tools return compact metadata by default; request images explicitly when
reviewing. See [HTML.md](HTML.md) for source/profile limits, examples and the
pause/resume workflow. Source is returned only by explicit `inspect_html`; normal
state and change events contain summaries. Failed optional previews do not undo
a successful composition. `compose_html` also reports compiler resource data;
identical synchronized requests skip compilation.

Inspection defaults to 50 objects (maximum 200) and a 1 MiB object-data budget.
Use `next_offset` until it is -1. Warnings describe returned objects; group summaries
cover groups represented on the page. Large human selections/lock lists are
bounded and expose their original count. Uncommitted human strokes are not part
of the rendered image. `include_image:false` returns facts without image data.
Previews stay within one megapixel and 4 MiB of PNG data; one private preview file
per canvas is reused and cleaned on document switching/shutdown. MCP returns an
image content block directly plus `image_revision`, width, and height metadata.
A preview warning after a successful edit does not undo that edit or authorize
replaying it. `committed`, `changed`, and `dry_run` distinguish these outcomes.
History diffs exceeding the metadata budget carry `diff_omitted:true`.

## Foundation and recipes

Layout modes: `row`, `column`, `grid`, `align`, `distribute`. Rows/columns follow
input order; the gap defaults to 16 units and origin to current combined bounds.
Grid cells use the widest/tallest item, with row-major placement; columns default
to the ceiling of the square root of the item count. Alignment accepts `axis:x|y`
and `alignment:start|center|end`; row/column alignment affects the cross axis.
Distribution sorts by current position, keeps outer bounds, and equalizes edge
gaps. It needs three items and rejects negative gaps: use row/column layout to
resolve overlaps. Explicit grid/row/column layouts leave sizes unchanged.

Targets are `{"id":"shape-id"}` or `{"group":"parent-id"}`. Flat groups translate
as a unit. Overlapping targets are rejected. Attached connectors follow their
nodes; they are excluded from layout bounds/movements. Compose can include
attached connectors with its nodes; they do not consume a grid/row/column cell.
Styling a group includes its connectors and text. Shared styles are one-time
patches, not persistent references or a background constraint engine.

Recipes produce ordinary shapes with predictable IDs and `parent` equal to their
recipe ID. A button is one rounded shape; an input has a frame, `/label`, and
`/value`; a card has a frame, `/title`, and `/body`. Recipe IDs are at most 112 UTF-8
bytes so derived shape IDs fit the existing 128-byte limit.

| Recipe | Default size | Inputs |
|---|---|---|
| `button` | 160 × 44 | `label`, `style`, `text_style` |
| `input` | 320 × 76 | `label`, `placeholder`, `style`, `text_style` |
| `card` | 320 × 180 | `label`, `body`, `style`, `text_style` |
| `primitive` | Existing native defaults | `shape` with any supported shape type |

All items accept `id`, `x`, `y`, `w`, `h`; layout replaces placement. Fonts use
installed Sans and the current canvas palette. Recipe `style` affects its surface
and shared typography; `text_style` overrides its text. Native shape dimensions
are world units and font sizes are points. Changing a recipe's text or styles can
produce overflow, reported by inspection. Individual shapes stay editable.

A compose payload, with `canvas` replaced by the reference returned by inspection:

```json
{
  "canvas":{"session":"SESSION","document":"DOCUMENT","generation":0,"revision":0},
  "items":[
    {"id":"email","kind":"input","label":"Email","placeholder":"you@example.com"},
    {"id":"submit","kind":"button","label":"Sign in"}
  ],
  "layout":{"mode":"column","gap":16,"x":80,"y":80}
}
```

Raw primitives support all current types, including freehand points, diagram nodes,
and arrows attached by `from`/`to` IDs. `apply_edits` accepts the existing command
format. Missing per-object revisions are filled only after the canvas revision
has been checked, protecting the plan from concurrent changes. `dry_run:true` on
apply/compose/arrange/style validates without committing; its preview is the
current canvas, not a speculative proposed drawing.

The same helper logic is available through the CLI:

```sh
sidesketch bridge tools
sidesketch bridge agent compose < arguments.json
sidesketch bridge compose < arguments.json
sidesketch bridge inspect < inspection-arguments.json
```

Expanded actions must fit the existing 256 KiB request, 1,000 command/batch,
10,000 object, 32 MiB document, and 100-step/8 MiB undo limits. No silent splitting
occurs. Errors carry field paths or command indices, with revision/lock failures
preserved. Disconnections and cancellation may happen after commit: inspect the
canvas before deciding what remains to do. Writes are never automatically replayed.

## Checks

```sh
make check
make check-sanitize
GDK_SCALE=2 make test-ui
python3 tests/mcp_resources.py
```

Tests use temporary canvases/settings, real subprocess pipes, modern/legacy MCP,
and inline-image decoding. Python is a development dependency only. Client
registration and measured resource results are recorded in `VALIDATION.md`.

Native paint/vector fields and HTML profile migration are documented in [HTML.md](HTML.md). The catalog exposes 21 tools; `sidesketch bridge tools` is the authoritative schema.
