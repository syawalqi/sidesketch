# HTML/CSS authoring in SideSketch 0.4

Use this path when HTML/CSS is requested or helps assemble a composed UI. Establish
a visible native canvas using the main skill first. Check the editor version and
tools: `compose_html`, `inspect_html`, `detach_html`. Older live editors/adapters
need an upgrade; the new CLI helpers `bridge compose-html`, `inspect-html`, and
`detach-html` accept the same JSON arguments if MCP discovery is stale.
See [connection.md](connection.md) when an old adapter cannot launch a window or
its catalog lacks HTML tools. Confirm the visible editor reports 0.4+ before
composing; opening the installed app does not refresh an adapter's catalog.

Read `~/.local/share/doc/sidesketch/HTML.md` (or `HTML.md` in the project checkout)
for the exact `native-1` profile and example.
This profile supports static forms/dashboard layouts with block/flex flow, simple
selectors, explicit colors, native typography and rounded controls. Do not submit
browser frameworks, Grid, scripts, external assets or unsupported CSS and assume
they will look right. Diagnostics identify unsupported styling and text that does
not fit. Prefer auto text heights, readable sizes, consistent spacing and clear
visual hierarchy; the markup format does not replace design review.

Send a fresh `canvas` reference, HTML with embedded/inline styles, and explicit
`x`, `y`, `width` on creation. Keep the returned `html_page.id`; use that `page_id`
for later updates. Give important elements stable explicit HTML IDs. Native IDs
for unnamed DOM paths can change when siblings are inserted. Only owned objects
are updated; the user can select/revise individual native objects normally.

On native revisions the page becomes paused. Read `inspect_html` for its saved
source/mapping and `inspect_canvas` with `scope: {"kind":"html_page","id":PAGE_ID}`
for the current objects and visual state. Preserve the user's edits with native
patches or reconcile them into HTML before an explicit `resume:true`. Do not use
resume to bypass a conflict or overwrite revisions you have not inspected. Shape
edits are not reverse-compiled into HTML. `detach_html` retains native objects and
removes the source link; undo can restore it.

Composition preserves the viewport, returns compact feedback and adds one undo
step. Inspect images and overflow facts explicitly after meaningful changes;
frame a new design using `focus_canvas`. Dry-run validates without committing,
and its image shows the existing canvas. On BUSY, wait for the gesture; on stale
revision, refresh and reconsider. A disconnected write might have committed.
Always inspect before retrying. Finish by saving the editable drawing.

Read every page of native objects/facts and check a readable image. A successful
compile does not guarantee zero native text-overflow warnings; font ink can
extend slightly beyond a tight label. Adjust the relevant typography/box and
inspect again. On an unpaused page, revise the HTML with stable element IDs. Once
native edits pause it, preserve them with ordinary targeted edits or finish the
review without changes; never resume solely to clean up warnings. Respect BUSY
while the user navigates. A scoped preview can be reviewed without reframing
their viewport.
