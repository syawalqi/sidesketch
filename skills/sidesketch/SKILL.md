---
name: sidesketch
description: "Use SideSketch to create, inspect, or improve editable diagrams and UI designs in a visible native canvas, including agent-authored HTML/CSS pages and native clickable prototypes. Trigger on requests to use SideSketch, draw or design there, preview HTML/CSS there, or tidy an existing SideSketch canvas. Exclude tasks only about its source code, builds, installation, or MCP configuration."
---

# SideSketch

Work in the same editable canvas the user can see. Announce this skill when you
start using it. Keep the requested content, language, and level of detail; shorten
or reorganize content only within the user's requested design scope.

## Start with a visible window

Before drawing, establish the actual SideSketch window, rather than producing an
offline image alone:

- **New design:** call `list_canvases`, then `create_canvas` with a descriptive
  name to open a separate native window. Leave existing windows intact.
- **Existing design:** list canvases and inspect the intended one. Use the named
  session, supplied file, or clear match to the user's request. If several are
  equally plausible, ask which to edit before writing.
- **Saved drawing supplied:** use `open_canvas` (SideSketch 0.5.2+) with its
  absolute file path, then inspect the returned `canvas`. It opens a separate
  visible editor or reuses that exact file's current canvas, including unsaved
  edits. Do not rebuild its objects into a new document to simulate opening.
  See [connection.md](references/connection.md) for examples and failures.
- Verify that discovery/inspection identifies the ready editor and document.
  If the window is currently showing the **Home** screen (`state_page` reports
  `"start_screen": true`), read-only inspection leaves Home visible while
  mutating edits (`apply_edits`, `compose`, `compose_html`), `focus_canvas`,
  and undo/redo reveal the editor canvas automatically.
  Use desktop window inspection/activation if available to reveal a hidden
  window. `focus_canvas` frames content inside a window; it does not activate
  that desktop window. Do not change compositor settings to reveal it.
- For a new canvas, deliberately frame the composition when it becomes useful
  to view. Preserve the human viewport during existing-canvas edits unless the
  user requests navigation. Scope previews without moving their view.

Prefer the SideSketch MCP tools. If unavailable, disconnected, or unable to find
a visible editor, read [connection.md](references/connection.md) for the native
CLI fallback and desktop-environment checks. Confirm a real window is available
before claiming the shared-canvas workflow is ready. If desktop access cannot be
established, report the blocker instead of silently substituting a static image.
An adapter started before an app upgrade can have stale tools or a deleted
executable path. Use the installed CLI as described in that reference; preserve
the user's editors and connections.

## Choose the design path

- Diagrams, flows, architecture, and diagram cleanup:
  [diagrams.md](references/diagrams.md).
- Screens, forms, dashboards, and UI wireframes:
  [wireframes.md](references/wireframes.md).
- Clickable app flows and connected screen frames (SideSketch 0.6+; native MCP
  preview controls in 1.1+): [prototypes.md](references/prototypes.md).
- Agent-authored HTML/CSS for editable UI pages (SideSketch 0.4+):
  [html.md](references/html.md). Read it when using the HTML workflow; native artwork
  edits pause HTML replacement and must be preserved.
- Schema-first validation, edit outcomes, byte preflight, spacing checks,
  proposed previews, persistent `card_stack` layouts, semantic `role` filters,
  and `shared_instance` headers (SideSketch 1.1+):
  [layout.md](references/layout.md).

When the user asks to try HTML in SideSketch, create the page through
`compose_html` (or `bridge compose-html`). Ordinary shape composition alone does
not demonstrate HTML authoring. Source is saved inside the drawing.

Inspect the existing composition or supplied reference first. Check
`editor_version` and consult the live tool schemas (`sidesketch bridge tools`)
before constructing unfamiliar arguments (for example: shape outline `width` vs
vector `stroke_width`, `#RRGGBB` hex colors, `stroke_opacity`, native `M/L/C/Z`
vectors vs HTML/SVG normalization, and frame property restrictions). Reuse
existing conventions. SideSketch 1.1+ supports bounded persistent `card_stack`
layouts, semantic `role` filtering, and `shared_instance` header geometry
sharing (format 6), while remaining an explicit native shape editor rather than
an arbitrary nested constraint engine; older editors use one-time style patches.

Build coherent sections from editable shapes. Use `compose` for primitives and
button/input/card recipes; `arrange` for rows, columns, grids, alignment, and
distribution; `style` for shared patches; `apply_edits` for precise corrections.
Use stable, meaningful IDs. Recipe members have the same flat `parent` ID: move
them with `{ "group": "recipe-id" }`, not just the frame's object ID. Flat groups
stay separate from screen ownership. SideSketch 0.6 screen frames use `screen`
membership and cannot nest; see the prototype reference for interactions.

Coordinates and dimensions are canvas units; `font_size` is points. For a new
design without a reference, an 8-unit spacing rhythm, 16–18-point body text,
24–32-point titles, and 1.2–1.35 line height are useful starting choices, not
requirements for every drawing. Fit boxes to readable content rather than
letting automatic shrinking decide the typography.

## Edit safely while the user works

Copy the exact returned `canvas` reference (`session`, `document`, `generation`,
`revision`) into each call. Inspect before the first edit; retain the latest
returned reference after each batch. Batch related changes into one useful undo
step. Mutations are sequential; do not issue concurrent writes to the canvas.

On `CONFLICT` or a document switch, inspect again and reconsider the remaining
work. On `BUSY`, wait for the affected human interaction to finish. A cancelled
or disconnected write may already have committed: inspect before retrying.
Verify `outcome` (`validated`/`no_change`/`applied`) and `created_count` /
`updated_count` / `deleted_count` on edit replies rather than assuming transport
success created objects. Use `dry_run: true` to preflight `expanded_bytes`
against the 256 KiB / 1,000-command caps (and split on `EXPANDED_SIZE_LIMIT`).
Plain `dry_run: true` returns the current canvas image; on SideSketch 1.1+, add
`preview_changes: true` on `apply_edits` with `dry_run: true` to inspect a
staged proposed preview without mutating live state. Never clear an existing
drawing to start over without an explicit request. Inspect shared history before
undoing another transaction.

## Review and finish

Inspect the full composition with an image, then use object/group/frame/region
previews where body text is too small to judge. Pair visual evidence with
measured facts:

- Check all pages (`next_offset` until `-1`); warnings apply only to returned
  objects. Compare `effective_font_size` with the intended size and check
  `overflow`, not just whether commands succeeded. On SideSketch 1.1+, request
  `include_text_metrics: true` and targeted `spacing_checks` (see
  [layout.md](references/layout.md)) to verify real text-ink gaps and font
  fallback runs separately from overflow.
- Look for text and arrow overlaps, clipped content, awkward wrapping, cramped
  notes, inconsistent alignment, weak contrast, and unintended placeholders.
  An overlap between an input frame and its own text is intentional; judge the
  visual roles rather than banning every intersecting bounding box.
- Repair observed defects and inspect the affected output again. A single
  low-resolution overview or zero overflow warnings alone does not prove quality.
  If image viewing is unavailable, state that visual review remains unverified.

Save the editable drawing with `save_canvas` and check the returned save status.
Export only when requested or needed for the agreed deliverable. Finish with the
canvas name, what changed, and any actual limitations. Leave the user's window
open; do not accumulate temporary exports or extra unchanged screenshots.


For a user-requested Figma Design handoff, SideSketch 0.5.1+ offers **Copy as SVG**
(Ctrl+Shift+C) on the selected objects. Labels are outlined paths, and Figma
connector/component behavior is not carried across. Keep the editable SS drawing
as the source. CLI/MCP can still export an SVG file for import; this release adds
no clipboard API to those transports. Report whether actual Figma paste was
verified rather than assuming that successful SVG generation proves it.
