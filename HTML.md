# HTML/CSS authoring — native-1

SideSketch 0.4 lets agents author a static UI using a small HTML/CSS profile.
The result is normal editable shapes and text on the visible native canvas.
There is no browser, JavaScript runtime, web server, code editor or background
file watcher. Buttons and inputs are visual designs, not running form controls.
HTML export remains a separate feature.

## Create, inspect, revise

Discover/inspect the intended canvas first. The MCP tools are `compose_html`,
`inspect_html`, and `detach_html`; equivalent CLI helpers are
`sidesketch bridge compose-html`, `inspect-html`, and `detach-html`. Each helper
reads one JSON arguments object from stdin. `bridge tools` lists the schemas.
Older already-running editors/adapters need restarting to discover these tools;
the new CLI is available as a fallback. Do not close a user's window to upgrade it.

```json
{
  "canvas": {
    "session": "SESSION_FROM_INSPECTION",
    "document": "DOCUMENT_FROM_INSPECTION",
    "generation": 0,
    "revision": 0
  },
  "page_id": "login",
  "x": 0,
  "y": 0,
  "width": 420,
  "html": "<!doctype html><html><head><style>body{background:#f1f5f9;padding:24px;font-family:sans-serif;font-size:16px}.card{display:flex;flex-direction:column;gap:12px;padding:24px;background:#ffffff;border:1px solid #cbd5e1;border-radius:16px}h1{font-size:28px}label{font-size:14px;color:#475569}input{height:48px;padding:12px;background:#ffffff;border:1px solid #cbd5e1;border-radius:16px}button{height:48px;background:#2563eb;color:#ffffff;font-weight:700;border-radius:16px}</style></head><body><form class=\"card\"><h1 id=\"title\">Welcome back</h1><label>Email</label><input id=\"email\" placeholder=\"you@example.com\"><label>Password</label><input id=\"password\" placeholder=\"Your password\"><button id=\"submit\">Sign in</button></form></body></html>"
}
```

Creation requires `x`, `y`, and `width`. `page_id` is optional on creation (a UUID
is generated); retain the returned ID. Updating an existing page requires its ID
and new `html`; omitted placement/width keep their previous values. Root width is
controlled by the tool; omit a fixed body width to reflow at another width.

Use meaningful HTML element IDs for elements you intend to revise. Native IDs
are deterministic per page and element; unnamed elements use DOM paths, which
can change when siblings are inserted. `inspect_html` returns the saved source
and a `members` map from native IDs to `#element-id` or DOM path. Ownership is
separate from flat native groups: selecting one control does not select a page.

Replies are compact by default. `include_image: true` requests a review image;
use `inspect_canvas` with `scope: {"kind":"html_page","id":"login"}` for paginated
native objects, bounds, overflow facts and images. Frame a newly created design
explicitly with `focus_canvas`; composition preserves the human viewport.
`dry_run: true` performs the same validation without saving source, changing
objects, or adding history. Its optional image shows the current canvas.

## Protect native revisions

An ordinary edit to a generated object pauses replacement from HTML. This applies
to both human edits and ordinary agent commands. Other pages and unrelated notes
remain independent. The selected page's small **HTML page / HTML paused** menu
offers **Select page** and **Keep shapes, detach HTML**.

On a paused page, `compose_html` returns `CONFLICT`. Read the saved source with
`inspect_html` and inspect the current native objects. Preserve the revisions
using ordinary edits, or reconcile them into the HTML before explicitly sending
`resume: true` with a fresh canvas reference. Do not resume merely to bypass the
conflict. This is not automatic two-way conversion from shapes to HTML.

Each composition, detachment, or native revision is one shared undo step.
Undo/redo restores source, shapes and paused state together. Updates preserve IDs
and attached connectors for surviving elements; deleting an element uses ordinary
native connector-detachment behavior. Unrelated objects are never deleted.
`detach_html` keeps all shapes and removes source ownership; bounded undo history
can retain its source until eviction. Copy/paste produces ordinary unlinked shapes.

## Supported profile

- Elements: `html`, `head`, `meta`, `title`, `style`, `body`, `div`, `main`,
  `section`, `header`, `nav`, `form`, `h1`–`h6`, `p`, `label`, `span`, `button`,
  `input`, `br`. Text blocks contain plain text and `<br>`; mixed rich inline
  runs are unsupported. Inputs display `value` or `placeholder` as native text.
- CSS: simple tag, `.class`, and `#id` selectors plus inline styles. Specificity,
  rule order and inheritance of typography/color apply. Embedded stylesheet
  comments are allowed. Use lowercase property/keyword names.
- Layout: `display:block|flex|none`, `flex-direction:row|column`, `width` in px/%
  or auto, `height` in px or auto; uniform `padding` and `margin`, and `gap` in px.
  Everything uses border-box sizing. Flex rows accept fixed/percentage-width
  children and equal remaining shares with `flex:1`. Column flex growth and
  wrapping are unsupported. Basic `align-items` and `justify-content` apply.
- Appearance: opaque `background`/`background-color`, `color`, and solid
  `border` using `#RRGGBB`; transparent/none background; `border:none|0`;
  `border-radius:0|16px`. Native rounded corners clamp to half the smaller side.
- Typography: one installed `font-family` or `sans-serif`, px `font-size` that
  converts to the native 10–200 point range, `font-weight:normal|400|bold|700`,
  `text-align:left|center|right`, and unitless native/Pango `line-height` 0.5–4.
  Default body background is white, margins are zero, and text is 16px with 1.2 line spacing; heading defaults descend from
  32px for h1 to 14px for h6. Height/wrapping are measured using Pango, not guessed.

This is a native design profile, not browser-compatible rendering of arbitrary
websites. Unsupported elements/properties/values, scripts, external assets,
stylesheets, fonts, media queries, CSS Grid, transforms, shadows and rich inline
text return diagnostics rather than silently dropping their visual effects.
Increase a fixed text/container height or use auto sizing if content does not fit.

## Storage, limits and resources

One immutable source copy per page is shared with history and saves. Only normal
objects, source, placement, element mappings and paused state persist; no DOM,
stylesheet tree, font-layout cache or page screenshot is retained by the importer.
The short-lived compiler exits before the canvas transaction commits. Compilation
runs off the GTK thread and cancels on disconnect, timeout, document switch or
shutdown. Concurrent revisions/locked objects cause `CONFLICT`/`BUSY`.

Limits: 64 KiB source/page, 1 MiB source/document, 32 pages, 2,048 DOM nodes,
depth 32, 256 CSS rules, and a 10-second compilation timeout. Expanded pages/actions
must fit the existing 256 KiB / 1,000-object action bounds, 10,000-object document
limit, 32 MiB file limit and 100-step/8 MiB history. Oversized actions fail atomically;
split complex designs into separately authored sections/pages. Capabilities expose
the profile and source limits. Composition reports compiler resource measurements;
an identical synchronized request skips the helper.

Source-containing drawings use format 3. New versions still read formats 1/2;
older versions reject format 3 rather than silently discarding source. Detaching
all sources returns subsequent saves to format 2. SVG/PNG/text exports always
render complete native content, independent of distant canvas detail reduction.

There is no total-process 250 MB cap. Resource validation compares equivalent
native and HTML-generated content, including editor, compiler, CLI and MCP clients.
See [VALIDATION.md](VALIDATION.md) and the [complete results](html-results.json)
for measured overhead, peak-accounting definitions and remaining limitations.
