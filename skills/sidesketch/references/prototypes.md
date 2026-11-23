# Native clickable prototypes (SideSketch 0.6+)

Use this workflow when the user wants connected screens or a clickable app flow.
Follow the skill's visible-window startup first; inspect `editor_version` before
using frames. An older open editor must be reopened by the user to load an upgrade;
do not close their window or discard unsaved work. Reconnect a pre-upgrade MCP
adapter to load the new frame/interaction schemas.

## Author the flow

- Establish the screens, names, dimensions, and intended actions. Use native
  `frame` shapes; screenshots, arrows, and ordinary rectangle borders do not
  create interactive screens. Frames have `label`, `x/y/w/h`, fill and stroke.
- Give each member shape a `screen` ID. Recipe items in `compose` also accept
  `screen`. Existing `parent` groups remain separate, flat, and within one screen.
  Coordinates stay in canvas space. Moving a frame carries its contents;
  resizing changes the clipping boundary without scaling or reflowing them.
- Link the actual button/background object with
  `interaction:{"action":"navigate","target":"destination-frame-id"}`.
  Decorative text above it can remain unlinked. Use `{"action":"back"}` for
  history navigation or `interaction:null` to remove a link. One click action
  per object; interactive objects must belong to a frame.
- Mark one frame `prototype_start:true`, clearing an existing marker in the
  same transaction if necessary. Use `inspect_canvas` with frame scope and
  pagination to verify membership and targets. Keep the human viewport intact
  unless navigation is requested.

Example recipe, after both frames exist:

```json
{"items":[{"id":"create-account","kind":"button","screen":"login",
 "x":24,"y":700,"w":342,"h":48,"label":"Create account"}]}
```

Then set the generated button's interaction with `apply_edits` using the latest
canvas reference. Choose the ID from inspection; do not invent a group-level
interaction. `focus_canvas` accepts `scope:{"kind":"frame","id":"login"}`.

## HTML artwork and native editing

For HTML-authored screens, continue using `compose_html`; then create a frame
around the resulting page and assign its native member IDs. Metadata edits alone
do not pause HTML synchronization. Retained element IDs keep their membership
and interactions across recompilation; new members inherit a uniform existing
page assignment. Resize the frame explicitly when page dimensions change.
Geometry edits, including moving an owned page with its frame, still pause HTML
replacement: inspect before explicitly resuming it.

Human canvas drops change membership automatically. API moves retain membership
unless explicitly reassigned. Batch frame and member assignments atomically within
the existing request limits, or create the frame first and assign members in
revision-guarded chunks. Whole groups must share a screen. Never wrap unrelated
human artwork merely because it is nearby.

## Review and handoff

The native UI offers **Objects** / **Screens** (**F2** or **Ctrl+F**),
**Properties** (**F3**, including frame/prototype actions when selected), and
**Play**.
Prototype mode exposes a draggable blue connection dot and a keyboard-accessible
interaction dialog. Play starts the selected frame, otherwise the marked start
or first frame. Width fits without enlargement above 100%; tall screens scroll.
Back restores the prior scroll, Restart returns to the preview's initial screen,
and Escape restores the editor view and selection. History is bounded to 100 steps.

Use actual native Play verification to test authored click paths:

- On SideSketch 1.1+, MCP and `bridge agent` expose four native preview tools:
  `start_preview` (optional `frame_id`), `activate_preview_control` (`control_id`
  plus `preview_revision`), `preview_back` (`preview_revision`), and
  `exit_preview` (`preview_revision`). They reuse the native transition and
  scroll-restoration handler, keep preview state out of document revisions and
  undo history, and restore the editor camera/selection on exit.
- Pass the latest `preview_revision` returned by discovery, inspection, or the
  prior preview call; stale or wrong-screen controls fail safely.
- During playback, state reports `mode:"preview"`, `active_screen`,
  `preview_revision`, and `can_go_back`; document edits and camera changes
  return `BUSY` until `exit_preview`. Do not repeatedly retry a `BUSY` mutation.
- On older editors (`< 1.1.0`) that lack the preview tools, review scoped images
  and interaction links and report that interactive Play verification remains
  for the user.
- ID activation tests authored navigation semantics; use native pointer tests
  separately when verifying hit targets or occlusion.

Save with `save_canvas`. Keep the editable drawing as the source; SVG/PNG and
Figma handoff remain static and do not carry SideSketch interactions. This is a
native navigation prototype, with no working forms, JavaScript, animations,
nested frames, or interactive website export. For persistent `card_stack` and
`shared_instance` header layouts on SideSketch 1.1+, see [layout.md](layout.md).
