# Editable UI wireframes

Use SideSketch's primitives and recipes to convey screen structure and hierarchy.
If given a product reference, inspect its sections, typography, colors, and
repeated patterns first. Reuse those conventions. Do not silently replace the
requested design with a generic dashboard or add unrelated screens.

## Establish the composition

Choose the intended screen size and main content regions before placing controls.
Use a backmost rectangle as a screen/panel surface when helpful; it is an ordinary
shape, not a clipping frame or nested auto-layout container. Plan major sections
such as navigation, header, primary content, secondary content, and actions.

Use a compact shared style specification: background, surface, primary text,
muted text, border, and accent roles; a small type scale; and consistent gaps and
padding. Match a supplied reference rather than forcing a default palette. For a
fresh desktop wireframe, roughly 1100–1440 units of width, 24–40 units of outer
padding, and 16–24-unit section gaps are useful starting points.

SideSketch text sizes are points, not CSS pixels. Measure the rendered result;
do not transfer CSS dimensions mechanically. Prefer one clear primary action per
task area and use text hierarchy and spacing before adding more accent colors.

## Build sections with native recipes

Use `compose` recipes for repeated controls:

| Recipe | Default dimensions | Editable parts |
| --- | --- | --- |
| `button` | 160 × 44 | One rounded shape |
| `input` | 320 × 76 | Frame, `/label`, `/value` |
| `card` | 320 × 180 | Frame, `/title`, `/body` |

Provide real labels, placeholders, and body content. A form column can begin
with these items and `layout:{"mode":"column","gap":24,"x":80,"y":160}`:

```json
[
  {"id":"name","kind":"input","label":"Project name","placeholder":"Enter project name"},
  {"id":"email","kind":"input","label":"Contact email","placeholder":"you@example.com"},
  {"id":"save","kind":"button","label":"Create project"}
]
```

Recipe `style` patches the surface/shared typography; `text_style` overrides text.
Match repeated elements with the same settings. These are ordinary independent
shapes, not live reusable components: changing one recipe does not update others.
Move the complete control using `targets:[{"group":"email"}]`; its frame's
object ID alone does not include the label/value. Groups are flat, so do not
assign a new parent to a whole screen and break its recipe group membership.

Arrange related controls as rows, columns, or grids, then position each section
within the planned screen. Alignment and distribution do not resize elements.
One-time `arrange` / `compose` layouts do not reflow after text edits; inspect
and correct spacing after changes, or on SideSketch 1.1+ attach a persistent
`card_stack` (for product cards) or link a `shared_instance` header (for
multi-screen headers) and label repeatable parts with semantic `role` values
(see [layout.md](layout.md)). Use `apply_edits` to resize panels or reposition
individual recipe members when a precise repair is needed.

## Adapt useful Figma practices

Reuse the reference's visual language, build related sections coherently, keep
the result editable, retain object IDs, and review the complete composition.
These principles are adapted from the Figma screen/design-system workflows;
this skill does not require those skills or any Figma tools.

Do not promise Figma-specific features that SideSketch lacks: bound variables,
nested layout frames, component variants, image embedding, or interactive
prototyping. If a reference needs unsupported assets, explain the fidelity limit
and use an agreed schematic treatment rather than claiming an exact recreation.

## Review the actual screen

Check the full composition for hierarchy, whitespace, aligned edges, balanced
columns, and consistent repeated controls. Inspect smaller regions for label
legibility, contrast, clipping, awkward wrapping, and accidental placeholders.
Check measured overflow and font shrink facts too. Intentional containment of
text inside a card/input is not an erroneous overlap.

Fix observed issues within the requested screen. Save the editable canvas and
leave its native window open. Export a static image only when requested or part
of the agreed deliverable.
