# Local agent interface, version 1

SideSketch 1.1 extends the shared agent catalog (`bridge agent <tool>` and
`sidesketch mcp`) to 21 tools, adding `start_preview`,
`activate_preview_control`, `preview_back`, and `exit_preview` (bounded by
transient `preview_revision`), explicit edit outcomes and dry-run byte preflight
(`EXPANDED_SIZE_LIMIT`), opt-in `include_text_metrics` and `spacing_checks` on
`inspect_canvas`, opt-in staged `preview_changes` (`dry_run: true` only) on
`apply_edits`, semantic `role` fields and exact `role` inspection filtering, and
the typed `{"op":"layout",...}` command for format-6 persistent `card_stack`
and `shared_instance` header geometry. Older format 1–5 drawings retain their
existing formats and semantics; format-6 metadata requires a 1.1+ reader.

Screen frames use shape type `frame`, with the name in `label` and dimensions in
`x/y/w/h`. Assign ordinary objects with `screen: FRAME_ID`; existing `parent`
groups remain flat and cannot span screens. Moving a frame moves its contents;
explicit child geometry commands in the same transaction take precedence so
children move once. Resizing does not scale contents. `unframe` removes the
frame while retaining its artwork; `delete` removes frame and contents together.
Optional `interaction: {"action":"navigate","target":"FRAME_ID"}` or
`{"action":"back"}` defines a click action; `interaction:null` clears it.
One frame may have `prototype_start:true`. These features require drawing
format 5. Inspection/focus accept scope `{"kind":"frame","id":"FRAME_ID"}`;
composition recipes accept an optional `screen`. Existing tool names and wire
protocol version stay unchanged.

SideSketch 0.5 extends native paint and agent HTML operations without changing the wire protocol.
See [HTML.md](HTML.md). `bridge compose-html`, `inspect-html`, and `detach-html`
accept the corresponding MCP JSON arguments. Source-containing files use drawing
format 3; native-2 pages and new paint/vector fields use format 4. Plain legacy geometry stays compatible with format 2. Ordinary state
and change events expose HTML page summaries, never complete sources. Change
events include the drawing format and an empty page map after the final detach.

Use the same executable's `bridge` subcommand. It initializes GIO and JSON-GLib
without initializing GTK or opening a window. The shared libraries are dynamically
linked; the short-lived CLI's peak RSS is measured separately from the editor.
Any coding agent able to execute local commands can use this interface.

SideSketch 0.5.2 also supports `bridge agent open_canvas` with JSON input
`{"path":"/absolute/path/drawing.ldv.json"}`. It opens a separate visible editor
or returns the existing live canvas for the same resolved file. Its response
contains `canvas`, `pid`, `name`, `path`, and `reused`. Inspect the returned canvas
before editing. Missing files, loading errors, file locks and display failures
are explicit errors; this strict opening path does not restore backups or create
blank documents. See [MCP.md](MCP.md#opening-saved-drawings) for error codes,
timeout/retry behavior and permissions.

Camera zoom accepts 0.00001–8 (0.001–800%). Fit and scoped framing use the
same limits. Viewport camera x/y accept ±1,000,000,000 so wide framing can
include margins outside the drawing bounds. Drawing coordinate limits are unchanged.

Client discovery and opening share one ten-second deadline, including initial
and final probes; each peer probe is capped at one second. An incomplete scan
returns TIMEOUT instead of an authoritative empty list or a duplicate launch.
Targeted opening can reuse a known healthy owner despite an unrelated stalled
peer. Established watch streams remain unbounded after their handshake.

## Read and subscribe

`bridge list` prints sessions. `bridge state [--session UUID]` prints a JSON
snapshot, including document `id`, `generation`, `revision`, `objects`, `selection`,
`locked` object IDs, `preview`, `tool`, `viewport`, `zoom`, dirty/save status,
and undo/redo availability/authors. `protocol: 1` identifies the bridge version;
`version: 1` through `version: 4` identifies the drawing format. The bridge protocol
remains version 1 with additive options; the new CLI can still use old methods
against an older running editor. New methods require the 0.2 editor.

Objects have `id`, `type`, `revision`, `x`, `y`, `w`, `h`, `label`, `stroke`,
`fill`, `width`, `dashed`, `parent`, `from`, `to`, `elbow`, and `points`.
Optional version-2 style fields are described below; omitted fields use their
documented defaults.
Shapes use a top-left coordinate and positive dimensions. Line/arrow dimensions
are signed endpoint offsets. Freehand points are absolute `[x,y]` coordinates.
`ellipse` supports circles as equal width/height. Colors use `#RRGGBB`; fill may
also be `none`. A nonempty `parent` is a grouping identifier shared by members.

`bridge find --label TEXT` performs a case-insensitive substring lookup and
returns the matching objects with their IDs and revisions.

`bridge watch` first returns a snapshot, then newline-delimited event objects.
Use a separate connection/CLI invocation for editing. `changed` events contain
the document ID, generation, revision, actor, full created/updated objects, and
deleted IDs. `document_changed`, `saved`, and `save_failed` events use the same
envelope. `preview` events report uncommitted human objects at most 20 times per
second while connected. Empty preview arrays end a gesture. Snapshots also expose
the current locked IDs. Reconnect with a fresh snapshot; there is no persistent
event log or background AI loop.

## Apply edits

`bridge apply --actor NAME` reads one JSON command or an array (atomic batch)
per input line. Replies acknowledge each line with `ok` and the updated state.
Actor names are limited to 64 characters. The default actor is `agent`.

```json
{"op":"create","shape":{"id":"answer","type":"rounded","x":650,"y":220,"w":220,"h":120,"label":"Answer","stroke":"#79e3bd","fill":"#79e3bd"}}
{"op":"create","shape":{"id":"connection","type":"arrow","from":"question","to":"answer"}}
{"op":"move","id":"answer","dx":20,"dy":0}
{"op":"resize","id":"answer","changes":{"w":260,"h":140}}
{"op":"update","id":"answer","changes":{"label":"Another answer","dashed":true}}
{"op":"connect","id":"connection","changes":{"from":"question","to":"answer","elbow":true}}
{"op":"group","id":"answer","changes":{"parent":"discussion-group"}}
{"op":"delete","id":"connection"}
```

Supported types: `rectangle`, `rounded`, `ellipse`, `triangle`, `diamond`,
`hexagon`, `line`, `arrow`, `pen`, `text`. Create generates an ID when omitted.
Update/resize/connect/group accept partial `changes`; type, ID, and revision
are immutable through those operations. Set `parent` to an empty string to ungroup.
Connectors detach at their current endpoints when an attached object is deleted.

The CLI captures ID/revision pairs at the start of the stream and automatically
adds each existing object's `expected_revision`. It updates this cache after
each acknowledged line, including compact acknowledgments. A human edit made
while the stream waits for input therefore still causes a conflict. An explicit `expected_revision` overrides this, so an
agent can protect decisions made from an earlier read:

```json
{"op":"move","id":"answer","dx":20,"expected_revision":4}
```

Each transaction is one shared undo step. `bridge undo` and `bridge redo` use
that same chronological history. Inspect the state/authors before undoing.

## Conflicts and failures

- `BUSY`: an object or dependent connector is involved in a human gesture/text
  edit. Edit unrelated objects or wait and inspect state again. Read access and
  unrelated additions stay available. Undo/redo wait for active edits to finish.
- `CONFLICT`: an expected revision is stale/missing. Read state and reconsider
  the edit; do not blindly replay it.
- `DRAWING_CHANGED`: the user switched documents. The stream stops. Select the
  document again before continuing.
- `INVALID`: malformed geometry, unknown type, bad references, excessive batch,
  or another validation error. No partial batch is committed.
- On a disconnect, the last mutation may have committed. Inspect state before
  retrying. The client does not replay uncertain writes.

`--reveal` fits the document without changing saved geometry, but is suppressed
during a user gesture/pan. Without it, viewport and zoom are preserved.

## Wire protocol

Unix socket: `$XDG_RUNTIME_DIR/sidesketch/live-SESSION.sock`. The directory
must belong to the user and has mode 0700; socket mode is 0600. No TCP listener.
Normal close removes the socket; discovery ignores dead sockets after a crash.

Requests/responses are newline-delimited UTF-8 JSON. Methods include `state`, `find`, `watch`, `apply`, `validate`, `undo`, `redo`,
`save`, `export`, `render`, `history`, `viewport`, `highlight`, and `capabilities`. Each request has a string `id`; mutations also
include `document` and `generation` from the snapshot. Apply includes `commands`.

```json
{"id":"read-1","method":"state"}
{"id":"edit-1","method":"apply","actor":"assistant","document":"DOCUMENT_UUID","generation":0,"commands":[{"op":"move","id":"answer","dx":20,"expected_revision":4}]}
```

Replies: `{"id":"...","ok":true,"result":...}` or
`{"id":"...","ok":false,"code":"...","error":"..."}`. Subscription events
have `event` rather than a request ID. A subscribing client must distinguish
events from replies if it sends additional requests on the same connection.

Bounds: 256 KiB/request, 1000 commands/bridge batch, 10000 objects/document,
10000 points/stroke, 16384 bytes/label, finite coordinates within ±1000000,
32 MiB/document file, 16 connections, and 8 MiB outgoing queue per connection.
Slow readers are disconnected. Snapshots must fit the outgoing queue; very large
documents may need a smaller selection of objects in a future paginated API.
Undo is bounded to 100 steps/8 MiB; an individual transaction larger than that
is rejected. No unbounded socket history or screen-sized document bitmap is kept.

Text export wrapper values: `none`, `star`, `star-filled`, `triple-quotes`,
`hash`, `slash`, `three-slashes`, `dash`, `apostrophe`, `backticks`,
`four-spaces`, `semicolon`.


## Version 0.2 workflow options

Every subcommand supports `--help`; `bridge --help` lists shared options.
`bridge list` includes revision, dirty/save status, and object count. `--session`
accepts a full UUID, unique UUID prefix, or exact drawing name; ambiguous matches
fail without making edits. `capabilities` exposes the limits and method names.

### Small replies, pages, and render facts

`apply`, `undo`, and `redo` accept `--compact` (alias `--summary`). Their result
keeps document/session/revision, counts and status but sets `objects` to `[]`.
Committed compact acknowledgments include changed `revisions` (ID/revision pairs)
and `deleted` IDs, allowing a client to maintain conflict protection without a
second scene snapshot. `--quiet` suppresses successful output; errors still print
and return a nonzero exit code. Full replies remain the default.

`state --compact` returns metadata only. `state --offset 0 --limit 100` returns
an object page with `object_count`, `offset`, and `next_offset` (`-1` at the end).
Pin subsequent pages using all three values from the first result:

```sh
sidesketch bridge state --session UUID --offset 100 --limit 100 \
  --document DOCUMENT_ID --generation GENERATION --revision REVISION
```

Raw state requests use `document`, `generation`, and
`expected_document_revision`. A document switch returns `DRAWING_CHANGED`; an
intervening edit returns `CONFLICT`. Restart pagination after either response.
Choose a smaller page for point-heavy objects; a single object always fits the
8 MiB queue. The internal `revisions_only: true` state option returns only IDs
and revisions for stream clients.

`state` and `find` accept `--facts`. Each returned object gains a `render` object
with `text_width`, `text_height`, `effective_font_size`, `overflow`,
`ellipsized: false`, effective `text_color`, `line_height`, and `fill_opacity`.
Facts are calculated on request with the same Pango layout as the renderer.
The native editor retains runtime bounds and viewport images within a shared
32 MiB raster pool. Shapes and labels share a direct drawing transform.
Interactive paints compose available pixels; resumable low-priority work fills
missing regions and sharpens zoom previews without changing document data. These previews can temporarily
show incomplete newly exposed regions while navigation remains responsive.
The native canvas also hides unreadable labels and uses text-placement bars in
distant overviews. This affects only the interactive display: `render`, exports,
object data and `--facts` retain full text and detail. Large ordinary state
responses are frozen within one main-loop turn and sent as immutable segments;
their schema, ordering and revision consistency remain unchanged.
Fact requests do not retain
a separate whole-document metric cache or screenshot loop. Colors refer to the
default dark canvas; export themes can change automatic contrast.

### Styling and search

Optional object fields and defaults:

| Field | Default / accepted values |
|---|---|
| `font` | `Sans`; installed family name, at most 128 bytes |
| `font_size` | 14 points; 10–200 |
| `bold` | false |
| `text_color` | `auto` or `#RRGGBB`; auto accounts for background and fill |
| `align` | shapes: `center`, text: `left`; `left`/`center`/`right` |
| `valign` | shapes: `center`, text: `top`; `top`/`center`/`bottom` |
| `padding` | shapes: 4, text: 0; 0–100 world units |
| `line_height` | 1; 0.5–4 |
| `fit` | shapes: `shrink`, text: `wrap`; word wrapping, no forced mid-word breaks |
| `fill_opacity` | 0.16; 0–1, including opaque fills |

Shapes preserve their geometry. Shrink fitting stops at 10 points, then sets an
overflow fact and draws an orange corner. Standalone text uses measured bounds.
Default style fields are omitted from serialized objects; clients should apply
the defaults in this table. Update a field explicitly to reset it to its default.

`find TEXT` is shorthand for `find --label TEXT`. Filters combine: `--id`,
`--type`, `--color` (stroke or fill), `--since-revision`, and
`--region X Y W H` (bounding-box intersection). Search remains case insensitive.

A `reorder` edit accepts an absolute back-to-front `index`, with the usual ID
and expected revision. For example, index 0 sends an object to the back.

### Validation and transaction history

`apply` accepts either JSONL or complete multiline objects/arrays; input is
incrementally framed and limited to 256 KiB per command/batch. Use one array for
an atomic batch. `validate` or `apply --dry-run` runs model, revision, reference,
file-size and undo-budget validation without modifying the drawing, history,
autosave schedule, or viewport. Execution failures include zero-based
`command_index`; aggregate size/budget failures apply to the batch as a whole.

`history` returns retained transaction summaries: original `actor`,
`timestamp_us`, revision range, bytes, and undo/redo stack. `--diff` adds before/
after objects and defaults to one transaction; use `--offset` and `--limit` to
page the retained list (undo chronological order, then redo). It is bounded by
the existing 100-step/8 MiB history and is not a persistent activity database.
Large diffs remain subject to the outgoing queue limit.

Changed watch events include each created/updated object's `_index`. To replay,
remove deleted and updated IDs, then insert created/updated objects in ascending
index order. Undo restores the original positions. Events distinguish `actor`
(the invoker) from `transaction_actor` (the original edit author). Revision jumps
on undo reflect restored objects; they do not indicate an author change.
`document_changed` has `reset: true`: discard the previous scene and fetch a new
snapshot or pages. Other events have `reset: false`.

### Live export, preview, save, and viewport

```sh
sidesketch bridge save --session UUID --compact
sidesketch bridge export --session UUID --output /tmp/drawing.svg --theme light
sidesketch bridge render --session UUID --viewport
sidesketch bridge render --session UUID --id question
sidesketch bridge highlight --session UUID --id question --compact
sidesketch bridge viewport --session UUID --id question --compact
```

Export/render read the committed in-memory drawing, including edits not yet
saved. They preserve the human viewport. Use `--selection`, `--id ID`,
`--viewport`, or `--region X Y W H`; default scope is the entire document.
Export supports `--format svg|png|text`, `--background canvas|transparent|HEX`,
`--theme dark|light`, `--scale 1|2`, `--title`, `--legend`, and `--frame`.
Text exports accept the existing columns/ASCII/fence/wrapper options. `save`
returns only after the durable save succeeds; it reports failure directly.

PNG export scales down to stay within 24 megapixels and 16,384 pixels per side.
It renders/encodes in 64-row strips using the already linked zlib library; the
largest strip is 4 MiB, with small row/compression buffers, rather than a full
24-megapixel bitmap. Its reply reports actual `width` and `height`. SVG stays
vector. `render` always produces PNG, capped at one megapixel, and returns a
`path` to a private 0600 file next to the session socket. Each session has one
preview path: another render replaces it, document switching removes it, and
normal shutdown removes it. Bridge previews have no retained bitmap cache,
permanent render loop, or preview helper process. The interactive canvas has a
separate bounded viewport cache; it is not used for preview/export rendering.
Startup removes old, owned socket/preview pairs only after a refused connection;
active and recently created sockets are kept.

`highlight` outlines one object for three seconds without changing the human
selection or viewport; omit `--id` to clear it. `viewport --id ID` frames an
object; `--fit` frames the drawing; `--x X --y Y --zoom Z` sets the top-left world
position and zoom. Viewport changes return BUSY during a human interaction.

Authenticated actors/read-only access, persistent event replay, comments,
a layer panel, auto-layout, and the feature bundle in issue 34 remain deferred.

## Version 0.3 agent tools

The local MCP adapter and CLI helpers share the same native schemas and execution.
`bridge tools` returns the catalog without connecting to a canvas; `bridge agent
TOOL` reads one JSON arguments object from stdin. `bridge inspect`, `compose`,
`arrange`, and `style` are shorthand aliases. These helpers require the full
`canvas` identity and revision returned by discovery/inspection and a 0.3 editor.
The additive socket method `agent` takes `tool` and `arguments`; existing methods
retain their compatibility. `capabilities` and snapshots expose `editor_version`.
See [MCP.md](MCP.md) for shapes, recipes, layout, pagination, images, and client setup.
