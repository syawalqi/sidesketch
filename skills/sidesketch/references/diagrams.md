# Diagram composition and cleanup

Start from the actual content and relationships. Preserve exact figures,
technical distinctions, language, and caveats unless the user authorizes edits.
For a cleanup request, keep the established structure where it works and repair
the affected spacing and labels rather than rebuilding the entire drawing.

## Plan the reading path

- Choose a clear primary direction: left-to-right for a short pipeline, or
  top-to-bottom with aligned branches for a larger flow. Avoid a serpentine path
  that makes the reader repeatedly reverse direction unless it conveys meaning.
- Keep comparable stages similar in size and style. Give different colors or
  line treatments a consistent meaning and explain that meaning where needed.
  Do not turn the status colors from one project into a universal palette.
- Put the main action in each node. Move lengthy rationale into nearby notes
  with a clear association. Keep the title and legend outside connector lanes.
- Choose node dimensions from readable labels and expected line counts. As a
  starting point, use 240–320 units of width, 16–24 units of internal padding,
  and 48–80 units of inter-node space. Adjust to the content and measured facts.

## Construct the graph

Create nodes first, then attached arrows using `from` and `to`. Layout helpers
are useful for a row or column of nodes; do not arrange the arrows as grid cells.
For a branch, align the alternatives and leave a lane for the split and merge.
Keep comparison labels and protocol notes clear of those lanes.

An editable pipeline can be composed with primitives like these (supply the
current `canvas` reference in the tool call):

```json
[
  {"id":"collect","kind":"primitive","shape":{"type":"rounded","x":80,"y":160,"w":280,"h":140,"label":"Collect data\nValidate sources","font_size":18,"line_height":1.25,"padding":16,"fit":"wrap"}},
  {"id":"prepare","kind":"primitive","shape":{"type":"rounded","x":440,"y":160,"w":280,"h":140,"label":"Prepare data\nClean and deduplicate","font_size":18,"line_height":1.25,"padding":16,"fit":"wrap"}},
  {"id":"collect-prepare","kind":"primitive","shape":{"type":"arrow","from":"collect","to":"prepare"}}
]
```

Apply the chosen surface, border, and text colors consistently. Do not depend on
the default translucent fill for a design that needs opaque panels:
`fill_opacity:1` is explicit. A low-opacity fill may look very different from its
hex color on the dark canvas.

Attached connectors follow moved/resized nodes. Straight and simple elbow
routes are available; neither performs general obstacle avoidance. Inspect the
rendered route and move nodes or use the supported route intentionally when it
crosses unrelated text. Avoid ornamental arrows whose endpoints imply false
relationships. A grouped recipe must move as a group.

## Check the drawing

Use a full composition preview to check reading order, balance, and connector
crossings. Then inspect dense nodes, branch labels, and notes at a readable scale.
Check `overflow` and `effective_font_size`; shrinking to 10 points may remove a
warning while leaving an unreadable diagram. Prefer growing a node, improving a
line break, or moving an authorized detail to a note.

A text box can be within its bounds yet still feel cramped. Check line spacing,
distance from arrowheads, and separation between notes and unrelated nodes.
Do not fix crowding by reducing every font size or zooming the human's canvas
out. After a targeted repair, recheck the affected region and save the drawing.
