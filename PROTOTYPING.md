# Screens and clickable prototypes

SideSketch 0.6 builds native prototypes from editable shapes. A prototype lets
you test navigation between designs; inputs remain artwork and do not submit
forms or run JavaScript. SVG/PNG exports remain static artwork.

## Build and connect screens

1. Choose **Screens → Phone**, **Desktop**, or **Custom screen**. Set a name and
   dimensions. Alternatively select existing artwork and choose **Frame
   selection**, which wraps it with 24 units of padding.
2. Draw inside the frame. Objects belong to that screen and move with it.
   Drag an object or group into another frame to move it into that screen;
   drop it onto empty canvas to detach it. Use **Move selection to screen**
   for explicit assignment. Resizing a frame clips its contents without scaling.
3. Use **Objects** (**F2** or **Ctrl+F**) to search labels/IDs and manage the
   **Screens** tab. Select a row to select that exact object; activate it or
   choose **Zoom to object** to find it. On narrow canvases or compact layouts,
   secondary tools stay accessible in the bottom dock's **Shapes** and **More**
   popovers.
4. Turn on **Prototype** (from **Properties** via **F3** or header overflow on
   narrow windows), select a button/object inside a screen, and drag its blue
   connection dot to another screen. **Click interaction…** also provides
   keyboard-accessible destination selection, Back, and removal. For grouped
   artwork, use Objects to select the exact clickable shape.
5. Select a frame and choose **Set starting screen**. Its canvas name receives
   a start marker. Frame names can be edited by double-clicking.
6. Save the drawing, then press **Play**. A selected frame takes precedence
   over the designated starting screen; otherwise the start marker or first
   frame is used.

**Play** centers the screen and scales down to fit its width, without enlarging
above 100%. Tall screens scroll with the wheel, scrollbar, arrows, Page Up/Down,
Home, and End. Click linked objects to navigate. Decorative text over a linked
button does not intercept its interaction. **Back** or Backspace restores the
previous screen and its scroll position; **Restart** or R returns to the screen
where this preview started. Escape restores the editor camera, selection, tool,
and sidebar. Tab and Enter operate the native preview controls; Ctrl+S saves
and Ctrl+Q closes the drawing. Editing controls are disabled during playback.

Deleting a frame deletes its contents and removes incoming interactions, all
in one undoable edit. **Unframe** keeps its artwork and removes screen-specific
interactions. Frames do not nest; existing groups must stay within one screen.
Copying a frame includes its contents. Paste remaps copied links, preserves
valid same-document destinations, and removes unavailable cross-document links.
Copies do not become the starting screen automatically.

## Agent authoring

Discover/open the visible canvas and inspect its current `canvas` reference.
Use the same ordinary APIs as other designs:

- `apply_edits`: create a shape with `type:"frame"`, name in `label`, and
  dimensions in `x/y/w/h`. Set `prototype_start:true` on at most one frame.
- Set `screen:"frame-id"` on ordinary shapes. `compose` recipes also accept
  `screen` on the item. Group membership (`parent`) remains separate.
- Set `interaction:{"action":"navigate","target":"frame-id"}` or
  `interaction:{"action":"back"}` on an object inside a screen. Clear it
  with `interaction:null`.
- Inspect/focus using `scope:{"kind":"frame","id":"frame-id"}`. Inspection
  returns that frame and its contents. Paginate as usual.
- Moving a frame moves its contents. Explicit child geometry commands in the
  same transaction take precedence, so each child moves once. API object moves
  retain membership unless `screen` is explicitly changed; automatic reassignment
  applies to human canvas drops.
- `unframe` is an undoable edit command. `delete` includes frame contents.

For example, after creating `login` and `register` frames, a button can be:

```json
{"op":"create","shape":{"id":"register-button","type":"rounded",
 "x":24,"y":700,"w":342,"h":48,"label":"Create account","screen":"login",
 "interaction":{"action":"navigate","target":"register"}}}
```

Wrap HTML-generated artwork by assigning its native IDs to a frame. Metadata
edits alone do not pause HTML synchronization. Recompilation preserves membership
and interactions for retained IDs; new members inherit an existing page's uniform
screen assignment. Native geometry edits still pause HTML replacement. Inspect
before resuming, and resize the screen explicitly if the HTML page height changes.

Play can be driven either natively in the UI or (in SideSketch 1.1+) via the
shared MCP and `bridge agent` preview tools: `start_preview`,
`activate_preview_control`, `preview_back`, and `exit_preview`. All four reuse
the native transition and scroll-restoration handler, track a transient
monotonic `preview_revision`, keep preview state out of document revisions and
undo history, and restore the editor camera, selection, and chrome on exit.
Inspect state to see `mode:"preview"`, `active_screen`, `preview_revision`, and
`can_go_back`; document mutations and viewport changes return BUSY until
preview exits. Use `save_canvas` to save successfully before handing the design
over.

Screen/prototype drawings use format 5 in the existing `.ldv.json` files (or
format 6 when persistent `card_stack`, `role`, or `shared_instance` layout
metadata is present). Older drawings still open; existing formats remain in use
when no new features need a newer format. Older SideSketch releases reject newer
format files.
