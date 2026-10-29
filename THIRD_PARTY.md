# Third-party source adaptations

SideSketch uses the system GTK, Cairo, Pango, GLib, JSON-GLib, and (in the
short-lived HTML compiler only) libxml2 libraries. It does not embed a browser.

## litehtml

Source: https://github.com/litehtml/litehtml at
`7ea295693f0a5fc22d1d5da1716d161cd04fba81`.
BSD 3-Clause: [full notice](licenses/litehtml-BSD-3-Clause.txt).
Copyright (c) 2013, Yuri Kobets (tordex).

`src/visual.c` contains altered gradient line projection, stop normalization,
and transparent-stop handling based on `src/background.cpp`
(`EndPointsFromAngle`, `prepare_color_points`, `color_points_transparent_fix`)
and `containers/cairo/container_cairo.cpp` (`draw_linear_gradient`).
They use SideSketch's bounded 2–8 stop representation and shared native Cairo
paint path. No litehtml document, layout engine, parser, or container is shipped.

## NanoSVG

Source: https://github.com/memononen/nanosvg at
`239e102ec2c691f2902e20ace2ed36ee4a35cfe6`.
zlib: [full notice](licenses/NanoSVG-zlib.txt).
Copyright (c) 2013–14 Mikko Mononen, memon@inside.org.

`src/svg.c` contains altered quadratic-to-cubic and endpoint-arc-to-cubic
normalization based on `src/nanosvg.h` (`nsvg__pathQuadBezTo`,
`nsvg__pathArcTo`). The upstream arc routine credits canvg's implementation
of the SVG arc specification. These are adaptations, not the original source:
SideSketch uses doubles, atan2, strict flags, finite coordinate limits,
coincident endpoint no-ops, and bounded command emission. Its libxml2 traversal,
attribute validation, object storage, and rendering are separate. NanoSVG's XML
parser, file loading, full importer, and rasterizer are not included.

The notices above and in `licenses/` accompany source and installed binaries.
