# Schema-first authoring, validation, spacing, and persistent layouts (SideSketch 1.1+)

Check `editor_version` from `list_canvases` or `inspect_canvas` and inspect live
schemas with `sidesketch bridge tools` before constructing unfamiliar payloads.
Older editors (`< 1.1.0`) lack format-6 layout commands, `spacing_checks`,
`preview_changes`, and MCP preview tools; fall back to ordinary static shapes
and native Play UI when connected to an older editor.

## Strict schema rules and common pitfalls

- **Outline width vs vector stroke width:** ordinary shapes use `width`
  (`0.5`–`32`), never `stroke_width`. Native vector path segments inside
  `vector.paths` use `stroke_width` (`0`–`64`).
- **Colors:** use 6-digit hex `#RRGGBB` (`stroke` must be hex; `fill` accepts
  `#RRGGBB` or `"none"`). Named CSS colors like `"red"` are rejected.
  Outline translucency uses `stroke_opacity` (`0`–`1`), fill translucency uses
  `fill_opacity` (`0`–`1`).
- **Native vectors vs HTML/SVG:** native `vector.paths[].commands` accept only
  normalized `M`, `L`, `C`, and `Z` command arrays. If you have general SVG
  paths (`H`, `V`, `Q`, `A`, relative commands), author them through
  `compose_html` (`native-2`) so the compiler normalizes them cleanly.
- **Screen frames (`type: "frame"`):** frames accept `label`, `x`, `y`, `w`,
  `h`, `fill`, `fill_opacity`, `stroke`, `stroke_opacity`, `width`, `dashed`,
  and `prototype_start`. Do **not** set `corner_radius`, `parent`, `screen`, or
  `interaction` on a frame. Minimal and styled frame examples:

```json
{"op":"create","shape":{"id":"home","type":"frame","label":"Home","x":0,"y":0,"w":390,"h":844}}
```

```json
{"op":"create","shape":{"id":"menu","type":"frame","label":"Menu","x":440,"y":0,"w":390,"h":844,"fill":"#faf7f2","fill_opacity":1,"stroke":"#d9c7b2","width":1,"prototype_start":true}}
```

## Verify mutation outcomes and byte preflight

Do not confuse transport success with a committed object change. Ordinary edit
tools (`apply_edits`, `compose`, `arrange`, `style`) return:

- `outcome`: `"validated"` (when `dry_run: true`), `"no_change"`, or `"applied"`.
- `created_count`, `updated_count`, `deleted_count`, and `metadata_only`:
  computed from the committed transaction delta before inspection pagination.
- `dry_run: true` additionally reports `expanded_bytes`,
  `expanded_bytes_limit` (`262144`), `command_count`, and `command_count_limit`
  (`1000`). If an expanded batch crosses 256 KiB, `EXPANDED_SIZE_LIMIT` reports
  the exact observed bytes and command count—split at independent operations or
  recipe boundaries rather than retrying the same oversized batch.

## Measure spacing and preview proposed edits

- Pass `include_text_metrics: true` on `inspect_canvas` to receive `line_count`,
  world-coordinate `text_ink` (`{x,y,w,h}` or `null`), `requested_font`,
  `resolved_fonts`, and per-run `font_runs` (useful for spotting font fallback).
- Pass `spacing_checks` (up to 100 explicit pairs) on `inspect_canvas`:

```json
{
  "scope": {"kind": "frame", "id": "form"},
  "include_text_metrics": true,
  "spacing_checks": [
    {"from_id": "name-label", "to_id": "name-input", "from_box": "text_ink", "to_box": "object_bounds", "axis": "y", "min_gap": 8}
  ]
}
```

  Overflow (`render.overflow`) and spacing (`spacing_results[].below_min_gap`)
  are separate facts: a label with `overflow: false` can still sit 1–2 units
  from its input. Explicit pairs avoid false positives on intentional button or
  badge containment. Both targets must belong to the requested `scope`; empty
  labels report `status: "missing_ink"`.
- Plain `dry_run: true` validates without changing the drawing and returns the
  **current** canvas image. To inspect the **proposed** result before
  committing, pass `dry_run: true` **and** `preview_changes: true` (with
  optional `scope`) on `apply_edits`. It renders from the validated staged
  transaction (including layout reflow) without changing live state, revision,
  history, or disk, and marks the image `preview_status: "proposed"` with
  `base_revision`.

## Persistent product-card stack (`card_stack`, format 6)

Attach a vertical stack to a flat grouped card (`parent` shared on one screen)
with a `rectangle` or `rounded` root, 4 ordered parts (`photo`, wrapping `text`
`title`, `price`, `quantity`), and optional top-right `badge`:

```json
{
  "op": "layout",
  "action": "attach",
  "kind": "card_stack",
  "id": "dp-card",
  "padding": 12,
  "gap": 8,
  "badge_offset_x": 8,
  "badge_offset_y": 8,
  "members": {
    "photo": "dp-photo",
    "title": "dp-title",
    "price": "dp-price",
    "quantity": "dp-qty",
    "badge": "dp-badge"
  }
}
```

- Editing `title` text/typography, resizing `photo.h`, resizing `root.w`, or
  moving `root`/its screen reflows all stacked children, grows/shrinks `root.h`,
  and keeps `badge` anchored to the photo's top-right in one undoable step.
- Direct edits to stack-owned axes (`root.h`, member `x`/`y`/`w`, `title.h`,
  `badge.x`/`y`) reject atomically with a detach hint (`{"op":"layout","action":"detach","id":"dp-card"}`).
- Detach preserves current native geometry. Deleting/ungrouping a required
  member auto-detaches while preserving remaining geometry. Complete copies
  remap member IDs; incomplete copies flatten to plain shapes.
- **Supported shape types:** box-driven shapes (`rectangle`, `rounded`,
  `ellipse`, `triangle`, `diamond`, `hexagon`, `text`, and `vector` icons) can
  participate in `card_stack` and `shared_instance` layouts (with `card_stack`
  roots limited to `rectangle`/`rounded` and titles limited to wrapping `text`).
  Freehand `pen`, `line`, `arrow` (unattached or attached connectors), and
  `frame` shapes are explicitly rejected across attach/link, load, native
  Properties, and MCP because their ink/endpoints do not follow box dimensions.
- **HTML replacement and layouts:** compatible `compose_html(..., resume=true)`
  updates keep existing layout membership and roles and reflow affected layouts
  atomically. Incompatible HTML replacements that remove or break an active
  `card_stack` or `shared_instance` member reject atomically on both `dry_run`
  and commit without mutating revision, history, or saved bytes (detach/unlink
  explicitly first if you intend to replace the structure).

## Semantic roles and shared header geometry (`shared_instance`, format 6)

- Assign optional `role` strings (e.g. `"drink-label"`, `"nav-list"`,
  `"nav-new"`) on editable shapes and query them cleanly with
  `inspect_canvas(..., scope=..., role="drink-label")`. Roles survive label
  renames and repeat independently across controls.
- Link a flat header group to a template root on another screen by matching
  unique non-empty member roles (all template and instance members must use
  supported box-driven shape types — no `pen`, `line`, `arrow`, or `frame`):

```json
{"op": "layout", "action": "link", "kind": "shared_instance", "id": "hdr-2", "template_id": "hdr-1"}
```

- Instances inherit root `(w, h)` and each part's `(dx, dy, w, h)` relative to
  its root while keeping their own root `(x, y)`, `screen`, labels, active
  fills/styles, and Play `interaction` targets.
- Editing template geometry updates all bound instances atomically in one undo
  step (capped at 200 instances / 1,000 changed objects). Direct geometry edits
  on inherited parts reject with an `unlink` hint; deleting the template or
  pasting a copied instance detaches while preserving geometry.

## Draft saving, format-6 backups, and rollback

- Untitled drawings auto-save under `~/.local/share/lazydraw-desktop/drawings`
  until saved elsewhere with **Save As** (which defaults to
  `~/Documents/SideSketch`).
- Drawings without roles or layouts save in formats 1–5 and rotate `<path>.bak`
  as before.
- Saving a drawing in **format 6** (with roles or layouts) isolates its backups
  from `.bak` so an older `1.0.x` reader cannot auto-recover a legacy `.bak`
  over a format-6 file: the first upgrade writes the previous format 1–5 copy
  durably to `<path>.pre-v6.bak`, and repeated format-6 saves rotate into
  `<path>.v6.bak`. Migration validates legacy `.bak` drawings before replacing
  a rollback copy. Backups from newer formats keep their original slots.
  When two different drawings compete for a slot, or a newer-format backup
  occupies it, SideSketch archives the copy that would otherwise be lost. It
  uses `<path>.bak.preserved` or the first unused numbered variant.
- If a primary file is corrupt, startup recovery selects the newest valid backup
  across `.v6.bak`, `.bak`, and `.pre-v6.bak` (ordering revisions only within the
  same document ID and using backup timestamps across different Save As
  documents), while refusing recovery and returning `UNSUPPORTED_VERSION`
  across all future versions `> 6` regardless of shape schema.
- To roll back explicitly for SideSketch `1.0.x`, copy `<path>.pre-v6.bak` to a
  `.ldv.json` path and open that copy in the older binary. Use the same copy
  procedure to open an archived backup in a version that supports its format.
- `open_canvas` strictly loads the target file without silently restoring any
  backup or substituting a blank canvas; valid drawings with format `> 6` check
  the document version before shape validation, return `UNSUPPORTED_VERSION`
  with upgrade guidance even when unfamiliar shapes appear, and never trigger
  backup recovery or modify the drawing or its backups.
