# SideSketch — issues found during live UI sketching

**Date:** 2026-10-21  
**Context:** drew a 55-object CapstoneDlingo dashboard wireframe through `sidesketch bridge apply`, iterated on layout, and read `BRIDGE.md` / `render.c` / `README.md`.  
**Status:** updated for the low-footprint 0.2 implementation (2026-10-23).
The original observations below are retained as historical context. Current status:

| Items | Result |
|---|---|
| 1–13 | Addressed: shared measured typography, explicit overflow, text/fill controls, legible themed/scoped exports, live export and save, annotations |
| 14 | Raster export downscales; finite allocation and text-cell limits deliberately retained |
| 15–23 | Addressed: compact replies, bounded history/diffs with author attribution, multiline JSON, dry-run, filters/help, viewport framing, name/prefix selection |
| 24 | Implemented in 0.3: local MCP, typed tools, inspection, layouts, and recipes |
| 25 | Deferred: persistent replay |
| 26 | Addressed: discovery summaries include document state |
| 27–29 | Deferred: actor authentication, access controls, and comments |
| 30 | Addressed: explicit temporary highlight/presence API |
| 31 | Bridge z-order implemented; full layer panel deferred |
| 32 | Bounded transaction summaries/diffs implemented; durable activity database deferred |
| 33 | One-shot layout foundation implemented in 0.3; persistent auto-layout and advanced routing deferred |
| 34 | Broader feature bundle remains deferred |
| 35–36 | Addressed: conservative stale socket cleanup, compact discovery and pinned pagination |
| 37 | Limits intentionally retained and exposed in capabilities/help |
| 38 | Execution failures include a command index; aggregate failures remain batch-wide |
| 39–43 | Addressed: bounded live renders, optional render facts, highlights, and one replaceable private preview per session |

Acceptance includes core/native UI/integration regressions, sanitizers, installed-size
checks, and measured before/after memory. See `VALIDATION.md`; no installed app or
live user document is modified by these checks.  
**Severity:** `high` = blocks fast human + agent sketching; `med` = friction; `low` = nicety.

## Text and rendering

1. **[high] Shape labels silently ellipsize when the box is short.** "Lihat Semua" became "Lihat Se..." at `h=30` and `h=36`; only `h=40` rendered it fully. The renderer reserves `h-16` for text, but nothing warns you.
2. **[high] Fixed-width text wraps mid-word.** The nav label "Pesanan" at `w=70` became "Pesana-" / "n"; `w=100` fixed it. No auto-grow, auto-shrink, or overflow warning.
3. **[high] Font is hardcoded to `Sans 14`.** Shape labels and standalone text both use it (`render.c`), with no size, weight, family, or line-height control.
4. **[high] Shape label color is hardcoded `#edf2f8`.** It ignores the shape's stroke/fill and has no contrast handling. Standalone text uses `stroke`, shape labels do not.
5. **[high] Fills are always 16% alpha.** `source(c, s->fill, .16)` means you cannot make a solid fill; brand colors are only tints.
6. **[med] No typography or alignment controls.** Text objects are left-aligned, shape labels centered; no per-object alignment, padding, or vertical-centering choice.
7. **[med] Truncation is invisible to the bridge.** `state` and `apply` acks show the full label string, not what was actually rendered, so an agent thinks text fits when it does not.

## Export and sharing

8. **[high] Exported PNG/SVG is transparent with near-white labels.** On a white background the tile labels disappeared completely; compositing over `#191e26` restored them.
9. **[high] CLI export has no background/theme option.** Only the UI export dialog has a "Canvas background" checkbox. Scripted exports get the transparent version.
10. **[med] No `bridge export` for the open document.** Export observes the file lock, so I had to copy the autosaved `.ldv.json` to `/tmp` and export the copy.
11. **[med] No save/flush command; copying races autosave.** I had to `sleep 1` before copying the document to make sure the 500 ms autosave had landed.
12. **[med] CLI export is whole-document only.** No region, selection, or per-screen export flag.
13. **[low] Export has no frame, title, or legend.** I added the wireframe caption as a text object manually.
14. **[low] Documented hard export limits.** 24 MP images, 1M cells / 10k columns for text export; large diagrams fail instead of downscaling.

## Bridge and agent workflow

15. **[high] Every ack returns the entire document.** `apply`, `undo`, `redo`, and `state` return the full object list; at 56 objects that is tens of KB per ack, and `apply` does it per input line. No `--quiet`, `--summary`, or `--fields`.
16. **[high] Undo history is opaque and unpredictable.** After four `undo` calls, my three fix batches were reverted but the original 55-object creation batch remained. `state` only exposes the next `undo_actor`/`redo_actor`, not a transaction list.
17. **[high] Undo/redo actors flipped mid-session.** During cleanup, `undo_actor` and `redo_actor` both reported `human` while a human rectangle (rev 103) was present and revisions jumped 88 → 104. There is no way to see which transaction belongs to whom.
18. **[med] JSONL input is a trap.** `apply` expects one command or array per line; pretty-printed multi-line JSON is parsed line-by-line and fails.
19. **[med] No dry-run or validate-only mode.** You only discover `INVALID` or `CONFLICT` after committing the request.
20. **[med] `find` only searches labels.** `bridge find --label TEXT` is the only filter; no type, ID, color, revision, or geometry search. A bare query errors with "Unknown bridge argument."
21. **[med] No subcommand help.** `bridge find --help` returns "Unknown bridge argument: --help"; top-level help is one line.
22. **[med] No viewport API.** State exposes zoom/viewport, but there is no setter or "frame these objects." `--reveal` fits the whole document, which can zoom out too far on a large canvas. I calculated world coordinates by hand.
23. **[med] Session selection requires a UUID.** `bridge list` shows names, but commands need `--session UUID`; no name or prefix matching.
24. **[med] No MCP server or typed tool schema.** Integration depends on each agent discovering the CLI and reading `BRIDGE.md`.
25. **[med] No event replay.** `watch` reconnects with a snapshot only; changes during a disconnect are lost (`BRIDGE.md` says there is no persistent event log).
26. **[low] `bridge list` lacks document state.** It shows session, name, path, and PID — not revision, dirty flag, or object count, so a second `state` call is always needed.
27. **[low] Actor names are self-declared.** Any local process of the user can connect and claim any `--actor`; attribution is not authenticated.
28. **[low] Socket access is all-or-nothing per local user.** Directory `0700`, socket `0600`; no per-agent permissions or read-only mode.

## Collaboration and features

29. **[high] No comments or annotations.** The object model has shapes and text only; discussion rationale has to become text boxes on the canvas.
30. **[med] No agent presence or pointer.** You cannot see what the agent is looking at or selecting until it edits something; there is no selection-highlight API.
31. **[med] No layer panel or bridge z-order operation.** Ordering follows the object array (creation order); no explicit "send to back"/"bring to front" over the bridge.
32. **[med] No revision diff or activity history.** Undo exists, but there is no "who changed what, when" view.
33. **[med] No auto-layout or advanced connector routing.** Only straight/elbow connectors; complex diagrams are fully manual.
34. **[low] Documented feature gaps:** no rotation, image embedding, reusable components/symbols, rich text, plugins, or cloud/accounts.
35. **[low] Stale sockets accumulate.** `$XDG_RUNTIME_DIR` had 3 `sidesketch` and 6 `lazydraw-desktop` sockets from previous runs; discovery ignores them, but the directory gets cluttered.

## Scale and robustness

36. **[med] Snapshots must fit the 8 MiB outgoing queue.** `BRIDGE.md` acknowledges that very large documents may need a paginated API; none exists yet.
37. **[low] Hard batch bounds.** 1,000 commands/batch, 256 KiB/request, 10,000 objects/document, 100 undo steps / 8 MiB — large wireframes need multiple batches.
38. **[low] No partial-batch recovery detail.** The docs say no partial batch is committed, but the error only gives a code/message; there is no per-command failure index.

## Highest-leverage items

For the "share ideas fast" goal, the five that matter most:

- **1–2** — text fitting (ellipsis and wrapping)
- **4–5** — label/fill contrast
- **8–9** — export legibility
- **15** — compact bridge acks
- **16–17** — undo transparency

## Perception and agent vision — addendum 2026-10-21 18:41

**Context:** 217-object registration/flow wireframe open in "Shared ideas"; agent reviewed it through `bridge state` plus one headless render of a copied file. Nothing fixed.

39. **[high] No visual channel to the agent — geometry only.** `bridge state` returns objects, but the agent cannot see what the user sees: no rendered text extents, no glyph overflow or clipping, no contrast, no visual balance. Any aesthetic judgement needs a render or screenshot, which the user does not want accumulating.
40. **[med] `state` exposes no derived render facts.** Labels come back as strings; there is no flag for "this label ellipsized", no computed text width/height, no effective font size or line-height, and no indication of the 16% fill alpha. Cross-ref #7, but the gap is broader than truncation: the agent cannot tell what actually renders.
41. **[med] No `bridge render` for the live document.** Only whole-document CLI export of an on-disk copy exists (#10), and that copy is last-save only (#11). There is no way to ask "render the current in-memory document" or "render the current viewport" without saving first.
42. **[low] No selection/highlight API for review.** The agent can read object IDs but cannot indicate what it is inspecting, or ask the human to look at a specific object; cross-ref #30.
43. **[low] No ephemeral preview convention.** Ad-hoc `/tmp` renders are the only option; there is no documented fixed path, TTL, or auto-cleanup, so repeated agent peeks leave artifacts unless the caller deletes them.


## Code review findings — 2026-10-23

44. **[fixed] Save/load size mismatch.** Edits and saves enforce the same 32 MiB
    file limit; oversized edits/saves preserve existing data and backups.
45. **[fixed] Save As recovery blocked by the original save failure.** A successful
    copy becomes the active path without requiring another write to the bad path.
46. **[fixed] Revision reuse after Save As.** Copy/load preserve or normalize the
    global revision counter; stale edits cannot match a recreated object.
47. **[fixed] Connector-only paste jumps to stored endpoints.** Clipboard
    serialization materializes displayed endpoints before detachment/remapping.
48. **[fixed] Multiline pasted text cropped in exports.** Shared Pango measurements
    determine text bounds, paste size, selection/hit geometry, and export bounds.
49. **[fixed] Undo watch events lose stacking positions.** Deltas carry insertion
    indices; integration checks reconstruct the same ordering after deletion/undo.

## Resource and export follow-up — 2026-10-24

50. **[fixed] Export popup extends beyond the screen.** Basic controls and a stable
    preview are shown first; additional settings are inside Advanced. The body
    scrolls, action buttons stay visible, and the window is bounded to the monitor
    work area. Format visibility is applied before mapping. Native checks cover
    all formats, expansion, 420 × 300 sizing, keyboard focus, and 1×/2× GTK scale
    on the fractional-scale desktop.
51. **[investigated] Higher RAM after real use.** Repeated workloads now use an
    isolated copy of the detailed 226-object drawing. Zoom is the largest warm-up
    increase; a test-only allocator probe identifies substantial Pango font-cache
    retention. Repeated work levels off within the measured workloads; results
    and limits are in VALIDATION.md. No speculative cache-flushing behavior was
    added to the editor. Image formats release the hidden text-preview contents.

## Agent convenience — 0.3

52. **[implemented] Local MCP access.** Native stdio adapter, modern/legacy protocol,
    typed schemas/examples, inline previews, and revision-protected tool calls.
53. **[implemented] Layout foundation.** Rows, columns, uniform grids, alignment,
    equal-gap distribution, and group-aware shared visual patches.
54. **[implemented] Small UI recipe set.** Buttons, labeled inputs, and cards expand
    into normal editable shapes in one atomic composition/layout transaction.

## Text rendering follow-up — 2026-10-26

55. **[fixed] Zoom changes text layout and line spacing.** Pango layouts are now
    created in canvas coordinates before the view/output transform is restored.
    Zoom, scaled previews, and 2×/downscaled PNG exports retain the same wrapping,
    fitting, and overflow decisions.
56. **[fixed] Attached connector labels stay at stored coordinates.** Labels follow
    the resolved straight/elbow path midpoint, with an 8-unit perpendicular gap.
    Drawing, bounds, hit testing, and inspection use the same placement.
57. **[fixed] Editing a standalone note resets its custom width.** Editing retains
    the width and measures height with the shared renderer. Autosizing no longer
    shrinks fonts to the old height or expands widths for unbreakable words;
    genuine horizontal overflow remains visible in render facts.
