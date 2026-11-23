#include "ld.h"
#include <glib/gstdio.h>
#include <string.h>

/* One catalog drives MCP discovery and validation for both transports. */
static JsonNode *schema(const char *type) {
  JsonNode *n = json_object_node();
  json_object_set_string_member(json_node_get_object(n), "type", type);
  return n;
}
static JsonNode *object_schema(void) {
  JsonNode *n = schema("object");
  JsonObject *o = json_node_get_object(n);
  json_object_set_object_member(o, "properties", json_object_new());
  json_object_set_array_member(o, "required", json_array_new());
  json_object_set_boolean_member(o, "additionalProperties", FALSE);
  return n;
}
static void property(JsonNode *n, const char *key, JsonNode *value,
                     gboolean required) {
  JsonObject *o = json_node_get_object(n);
  json_object_set_member(json_object_get_object_member(o, "properties"), key,
                         value);
  if (required)
    json_array_add_string_element(json_object_get_array_member(o, "required"),
                                  key);
}
static JsonNode *string_schema(int max) {
  JsonNode *n = schema("string");
  json_object_set_int_member(json_node_get_object(n), "maxLength", max);
  return n;
}
static JsonNode *enum_schema(const char *choices) {
  JsonNode *n = string_schema(64);
  JsonArray *a = json_array_new();
  char **parts = g_strsplit(choices, " ", -1);
  for (int i = 0; parts[i]; i++)
    json_array_add_string_element(a, parts[i]);
  g_strfreev(parts);
  json_object_set_array_member(json_node_get_object(n), "enum", a);
  return n;
}
static JsonNode *numeric(const char *type, double min, double max) {
  JsonNode *n = schema(type);
  json_object_set_double_member(json_node_get_object(n), "minimum", min);
  json_object_set_double_member(json_node_get_object(n), "maximum", max);
  return n;
}
static JsonNode *array_schema(JsonNode *items, int max) {
  JsonNode *n = schema("array");
  json_object_set_member(json_node_get_object(n), "items", items);
  json_object_set_int_member(json_node_get_object(n), "maxItems", max);
  return n;
}
static JsonNode *either(JsonNode *a, JsonNode *b) {
  JsonNode *n = json_object_node();
  JsonArray *choices = json_array_new();
  json_array_add_element(choices, a);
  json_array_add_element(choices, b);
  json_object_set_array_member(json_node_get_object(n), "anyOf", choices);
  return n;
}
static JsonNode *gradient_schema(void) {
  JsonNode *n = object_schema(), *stop = object_schema();
  property(stop, "offset", numeric("number", 0, 1), TRUE);
  property(stop, "color", string_schema(64), TRUE);
  property(n, "angle", numeric("number", -360000, 360000), TRUE);
  JsonNode *stops = array_schema(stop, 8);
  json_object_set_int_member(json_node_get_object(stops), "minItems", 2);
  property(n, "stops", stops, TRUE);
  return either(n, schema("null"));
}
static JsonNode *vector_schema(void) {
  JsonNode *n = object_schema(), *part = object_schema();
  JsonNode *box = array_schema(numeric("number", -1000000, 1000000), 4);
  json_object_set_int_member(json_node_get_object(box), "minItems", 4);
  property(n, "view_box", box, TRUE);
  JsonNode *command = array_schema(
      either(enum_schema("M L C Z"), numeric("number", -1000000, 1000000)), 7);
  json_object_set_int_member(json_node_get_object(command), "minItems", 1);
  JsonNode *commands = array_schema(command, 4096);
  json_object_set_int_member(json_node_get_object(commands), "minItems", 1);
  property(part, "commands", commands, TRUE);
  property(part, "fill", string_schema(64), FALSE);
  property(part, "stroke", string_schema(64), FALSE);
  property(part, "stroke_width", numeric("number", 0, 10000), TRUE);
  property(part, "fill_rule", enum_schema("nonzero evenodd"), FALSE);
  property(part, "line_cap", enum_schema("butt round square"), FALSE);
  property(part, "line_join", enum_schema("miter round bevel"), FALSE);
  JsonNode *matrix = array_schema(numeric("number", -1000000, 1000000), 6);
  json_object_set_int_member(json_node_get_object(matrix), "minItems", 6);
  property(part, "transform", matrix, FALSE);
  JsonNode *paths = array_schema(part, 128);
  json_object_set_int_member(json_node_get_object(paths), "minItems", 1);
  property(n, "paths", paths, TRUE);
  return n;
}
static void default_number(JsonNode *n, const char *key, JsonNode *value,
                           double number) {
  json_object_set_double_member(json_node_get_object(value), "default", number);
  property(n, key, value, FALSE);
}
static JsonNode *visual_schema(void) {
  JsonNode *n = object_schema();
  const char *colors[] = {"stroke", "fill", "text_color", NULL};
  for (int i = 0; colors[i]; i++) {
    JsonNode *color = string_schema(7);
    json_object_set_string_member(
        json_node_get_object(color), "pattern",
        !strcmp(colors[i], "fill")         ? "^(none|#[0-9a-fA-F]{6})$"
        : !strcmp(colors[i], "text_color") ? "^(auto|#[0-9a-fA-F]{6})$"
                                           : "^#[0-9a-fA-F]{6}$");
    property(n, colors[i], color, FALSE);
  }
  property(n, "font", string_schema(128), FALSE);
  property(n, "font_size", numeric("number", 10, 200), FALSE);
  property(n, "padding", numeric("number", 0, 100), FALSE);
  property(n, "fill_opacity", numeric("number", 0, 1), FALSE);
  property(n, "corner_radius", numeric("number", 0, 10000), FALSE);
  property(n, "stroke_opacity", numeric("number", 0, 1), FALSE);
  property(n, "fill_gradient", gradient_schema(), FALSE);
  property(n, "icon_color", string_schema(64), FALSE);
  property(n, "line_height", numeric("number", .5, 4), FALSE);
  property(n, "width", numeric("number", .5, 32), FALSE);
  property(n, "bold", schema("boolean"), FALSE);
  property(n, "dashed", schema("boolean"), FALSE);
  property(n, "align", enum_schema("left center right"), FALSE);
  property(n, "valign", enum_schema("top center bottom"), FALSE);
  property(n, "fit", enum_schema("wrap shrink"), FALSE);
  return n;
}
static JsonNode *const_string_schema(const char *value) {
  JsonNode *n = json_object_node();
  json_object_set_string_member(json_node_get_object(n), "const", value);
  return n;
}
static JsonNode *const_bool_schema(gboolean value) {
  JsonNode *n = json_object_node();
  json_object_set_boolean_member(json_node_get_object(n), "const", value);
  return n;
}
static JsonNode *not_schema(JsonNode *inner) {
  JsonNode *n = json_object_node();
  json_object_set_member(json_node_get_object(n), "not", inner);
  return n;
}
static JsonNode *required_only_schema(const char *field) {
  JsonNode *n = json_object_node();
  JsonArray *req = json_array_new();
  json_array_add_string_element(req, field);
  json_object_set_array_member(json_node_get_object(n), "required", req);
  return n;
}
static JsonNode *type_match_schema(const char *choices) {
  JsonNode *n = json_object_node();
  JsonObject *props = json_object_new();
  JsonArray *req = json_array_new();
  json_array_add_string_element(req, "type");
  json_object_set_member(props, "type",
                         strchr(choices, ' ') ? enum_schema(choices)
                                              : const_string_schema(choices));
  json_object_set_object_member(json_node_get_object(n), "properties", props);
  json_object_set_array_member(json_node_get_object(n), "required", req);
  return n;
}
static JsonNode *if_then_schema(JsonNode *cond, JsonNode *then_node) {
  JsonNode *n = json_object_node();
  JsonObject *o = json_node_get_object(n);
  json_object_set_member(o, "if", cond);
  json_object_set_member(o, "then", then_node);
  return n;
}
static JsonNode *forbid_fields_schema(const char *const *fields) {
  JsonNode *n = json_object_node();
  JsonArray *all = json_array_new();
  for (int i = 0; fields[i]; i++)
    json_array_add_element(all, not_schema(required_only_schema(fields[i])));
  json_object_set_array_member(json_node_get_object(n), "allOf", all);
  return n;
}
static JsonNode *shape_schema(gboolean complete) {
  JsonNode *n = visual_schema();
  if (complete) {
    property(n, "id", string_schema(128), FALSE);
    property(n, "type",
             enum_schema("rectangle rounded ellipse triangle diamond hexagon "
                         "line arrow pen text vector frame"),
             TRUE);
    property(n, "revision", numeric("integer", 1, 9007199254740991.), FALSE);
  }
  property(n, "vector", vector_schema(), FALSE);
  property(n, "label", string_schema(16384), FALSE);
  const char *coords[] = {"x", "y", "w", "h", NULL};
  for (int i = 0; coords[i]; i++)
    property(n, coords[i], numeric("number", -1000000, 1000000), FALSE);
  const char *refs[] = {"parent", "from", "to", "screen", NULL};
  for (int i = 0; refs[i]; i++)
    property(n, refs[i], string_schema(128), FALSE);
  property(n, "role", string_schema(64), FALSE);
  property(n, "prototype_start", schema("boolean"), FALSE);
  JsonNode *interaction = object_schema();
  property(interaction, "action", enum_schema("navigate back"), TRUE);
  property(interaction, "target", string_schema(128), FALSE);
  property(n, "interaction", either(interaction, schema("null")), FALSE);
  property(n, "elbow", schema("boolean"), FALSE);
  JsonNode *point = array_schema(numeric("number", -1000000, 1000000), 2);
  json_object_set_int_member(json_node_get_object(point), "minItems", 2);
  property(n, "points", array_schema(point, 10000), FALSE);
  if (complete) {
    JsonArray *rules = json_array_new();
    /* Frame-specific constraints: no corner_radius/vector/icon_color, and
     * screen/parent/interaction must be omitted or cleared. */
    JsonNode *frame_then = json_object_node();
    JsonObject *fto = json_node_get_object(frame_then);
    JsonObject *fprops = json_object_new();
    json_object_set_member(fprops, "screen", const_string_schema(""));
    json_object_set_member(fprops, "parent", const_string_schema(""));
    json_object_set_member(fprops, "interaction", schema("null"));
    json_object_set_object_member(fto, "properties", fprops);
    const char *frame_forbid[] = {"corner_radius", "vector", "icon_color",
                                  NULL};
    JsonArray *frame_all = json_array_new();
    for (int i = 0; frame_forbid[i]; i++)
      json_array_add_element(frame_all,
                             not_schema(required_only_schema(frame_forbid[i])));
    json_object_set_array_member(fto, "allOf", frame_all);
    json_array_add_element(rules,
                           if_then_schema(type_match_schema("frame"), frame_then));

    /* Non-frames cannot set prototype_start: true (omitted or false ok). */
    JsonNode *nonframe_then = json_object_node();
    JsonObject *nfprops = json_object_new();
    json_object_set_member(nfprops, "prototype_start", const_bool_schema(FALSE));
    json_object_set_object_member(json_node_get_object(nonframe_then),
                                  "properties", nfprops);
    json_array_add_element(
        rules, if_then_schema(not_schema(type_match_schema("frame")),
                              nonframe_then));

    /* corner_radius applies only to rectangle and rounded shapes. */
    const char *no_radius[] = {"corner_radius", NULL};
    json_array_add_element(
        rules, if_then_schema(
                   not_schema(type_match_schema("rectangle rounded")),
                   forbid_fields_schema(no_radius)));

    /* vector and icon_color apply only to vector shapes; vector requires vector. */
    const char *no_vector[] = {"vector", "icon_color", NULL};
    json_array_add_element(
        rules, if_then_schema(not_schema(type_match_schema("vector")),
                              forbid_fields_schema(no_vector)));
    json_array_add_element(
        rules, if_then_schema(type_match_schema("vector"),
                              required_only_schema("vector")));

    /* fill_gradient does not apply to vector/text/line/arrow/pen (null ok). */
    JsonNode *nograd_then = json_object_node();
    JsonObject *ngprops = json_object_new();
    json_object_set_member(ngprops, "fill_gradient", schema("null"));
    json_object_set_object_member(json_node_get_object(nograd_then),
                                  "properties", ngprops);
    json_array_add_element(
        rules, if_then_schema(type_match_schema("vector text line arrow pen"),
                              nograd_then));

    json_object_set_array_member(json_node_get_object(n), "allOf", rules);
  }
  return n;
}
static JsonNode *canvas_schema(void) {
  JsonNode *n = object_schema();
  property(n, "session", string_schema(128), TRUE);
  property(n, "document", string_schema(128), TRUE);
  property(n, "generation", numeric("integer", 0, 9007199254740991.), TRUE);
  property(n, "revision", numeric("integer", 0, 9007199254740991.), TRUE);
  return n;
}
static JsonNode *scope_schema(void) {
  JsonNode *n = object_schema();
  property(n, "kind",
           enum_schema("document viewport object group region html_page frame"),
           TRUE);
  property(n, "id", string_schema(128), FALSE);
  property(n, "x", numeric("number", -1000000, 1000000), FALSE);
  property(n, "y", numeric("number", -1000000, 1000000), FALSE);
  property(n, "w", numeric("number", .000001, 2000000), FALSE);
  property(n, "h", numeric("number", .000001, 2000000), FALSE);
  return n;
}
static JsonNode *targets_schema(void) {
  JsonNode *item = object_schema();
  property(item, "id", string_schema(128), FALSE);
  property(item, "group", string_schema(128), FALSE);
  JsonNode *n = array_schema(item, 1000);
  json_object_set_int_member(json_node_get_object(n), "minItems", 1);
  return n;
}
static JsonNode *layout_schema(gboolean compose) {
  JsonNode *n = object_schema();
  property(n, "mode",
           enum_schema(compose ? "row column grid"
                               : "row column grid align distribute"),
           TRUE);
  default_number(n, "gap", numeric("number", 0, 1000000), 16);
  property(n, "x", numeric("number", -1000000, 1000000), FALSE);
  property(n, "y", numeric("number", -1000000, 1000000), FALSE);
  property(n, "columns", numeric("integer", 1, 1000), FALSE);
  property(n, "axis", enum_schema("x y"), FALSE);
  property(n, "alignment", enum_schema("start center end"), FALSE);
  return n;
}
static JsonNode *commands_schema(void) {
  JsonNode *n = object_schema();
  property(
      n, "op",
      enum_schema(
          "create move resize update connect group delete reorder unframe layout"),
      TRUE);
  property(n, "shape", shape_schema(TRUE), FALSE);
  property(n, "changes", shape_schema(FALSE), FALSE);
  property(n, "id", string_schema(128), FALSE);
  property(n, "expected_revision", numeric("integer", 0, 9007199254740991.),
           FALSE);
  property(n, "index", numeric("integer", 0, 9999), FALSE);
  property(n, "dx", numeric("number", -1000000, 1000000), FALSE);
  property(n, "dy", numeric("number", -1000000, 1000000), FALSE);
  property(n, "action", enum_schema("attach update detach link unlink"), FALSE);
  property(n, "kind", enum_schema("card_stack shared_instance"), FALSE);
  property(n, "padding", numeric("number", 0, 200), FALSE);
  property(n, "gap", numeric("number", 0, 200), FALSE);
  property(n, "badge_offset_x", numeric("number", -200, 200), FALSE);
  property(n, "badge_offset_y", numeric("number", -200, 200), FALSE);
  property(n, "template_id", string_schema(128), FALSE);
  JsonNode *members = object_schema();
  property(members, "photo", string_schema(128), FALSE);
  property(members, "title", string_schema(128), FALSE);
  property(members, "price", string_schema(128), FALSE);
  property(members, "quantity", string_schema(128), FALSE);
  property(members, "badge", either(string_schema(128), schema("null")), FALSE);
  property(n, "members", members, FALSE);
  return array_schema(n, 1000);
}
typedef struct {
  const char *name, *description;
  gboolean mutation;
} Tool;
static const Tool tools[] = {
    {"compose_html",
     "Create/update editable native shapes from native-2 HTML/CSS (native-1 "
     "preserved on existing pages). Source is "
     "saved with the page. Requires width,x,y on creation; retains placement "
     "on update. Native edits pause replacement: inspect first, use ordinary "
     "edits to preserve revisions, or explicitly resume. No "
     "browser/JavaScript/assets. One undo step; source limit 64 KiB. Include "
     "images only for review.",
     TRUE},
    {"inspect_html",
     "Read one HTML page's saved source, element-to-native-ID mapping, "
     "placement and paused state. Inspect native objects/images with "
     "inspect_canvas scope html_page.",
     FALSE},
    {"detach_html",
     "Remove a page's HTML association while keeping every native shape "
     "unchanged. Undoable; source remains in bounded history until eviction.",
     TRUE},
    {"list_canvases",
     "Discover open canvases, their identities, counts, and editor versions. "
     "Works before any canvas is open.",
     FALSE},
    {"create_canvas",
     "Open a separate empty canvas; returns its canvas reference. Existing "
     "windows stay open. Requires a desktop display.",
     TRUE},
    {"open_canvas",
     "Open an existing drawing at an absolute path in a separate visible "
     "editor, or reuse its open canvas including unsaved edits. Returns the "
     "current canvas reference; inspect before editing. Never restores a "
     "backup or creates a missing file. Requires desktop/file access in the "
     "connector. On timeout/cancellation, list canvases before retrying.",
     TRUE},
    {"inspect_canvas",
     "Inspect a revision: paginated objects, measured text facts, group bounds "
     "and inline PNG. Scope by document, viewport, object, group or region. "
     "Use next_offset to continue; refresh canvas revision before editing.",
     FALSE},
    {"apply_edits",
     "Apply ordinary shape commands atomically as one undo step. Explicit "
     "canvas revision protects against concurrent edits. Optional dry_run "
     "validates without writing. Inspect before retrying an uncertain write.",
     TRUE},
    {"compose",
     "Create primitives, buttons (160x44), labeled inputs (320x76), or cards "
     "(320x180), optionally in a row, column or grid. Stable IDs; recipe "
     "members share parent=id. Use group targets to move whole recipes. One "
     "undo step.",
     TRUE},
    {"arrange",
     "Arrange objects or flat groups without resizing: row, column, uniform "
     "grid, alignment or equal-gap distribution. Default gap=16 and "
     "origin=current bounds. Attached connectors follow nodes; target their "
     "groups rather than arranging connectors individually.",
     TRUE},
    {"style",
     "Apply one shared visual style patch to objects or all members of flat "
     "groups. One undo step. Editable shapes remain independent.",
     TRUE},
    {"get_history",
     "Inspect the bounded shared undo/redo history, original authors and "
     "revision ranges. Undo is chronological across all authors.",
     FALSE},
    {"undo",
     "Undo one shared chronological edit. Inspect history first; other "
     "authors' edits may be at the top.",
     TRUE},
    {"redo", "Redo one shared chronological edit.", TRUE},
    {"save_canvas",
     "Durably save the current editable drawing; return save errors directly.",
     TRUE},
    {"export_canvas",
     "Export committed canvas to SVG, PNG or text at an explicit local output "
     "path. Never overwrites the editable drawing.",
     TRUE},
    {"focus_canvas",
     "Explicitly change the human viewport to the drawing, a "
     "group/object/region or an explicit viewport. Other tools preserve the "
     "viewport.",
     TRUE},
    {"start_preview",
     "Enter native Play mode at an explicit screen frame or the default "
     "selected/marked/first screen frame. Preserves editor camera and "
     "selection until exit_preview.",
     TRUE},
    {"activate_preview_control",
     "Invoke the authored navigate or back interaction of a control on the "
     "active Play screen. Requires current preview_revision.",
     TRUE},
    {"preview_back",
     "Navigate back through native Play history, restoring that visit's "
     "scroll position. Reports changed=false when history is empty.",
     TRUE},
    {"exit_preview",
     "Leave native Play mode and restore the editor camera, selection, and "
     "workspace chrome. Requires current preview_revision.",
     TRUE}};
JsonNode *agent_catalog(void) {
  JsonNode *catalog = json_array_node();
  for (guint i = 0; i < G_N_ELEMENTS(tools); i++) {
    const Tool *t = &tools[i];
    JsonNode *entry = json_object_node(), *s = object_schema();
    JsonObject *o = json_node_get_object(entry);
    json_object_set_string_member(o, "name", t->name);
    json_object_set_string_member(o, "description", t->description);
    if (strcmp(t->name, "list_canvases") && strcmp(t->name, "create_canvas") &&
        strcmp(t->name, "open_canvas")) {
      property(s, "canvas", canvas_schema(), TRUE);
      property(s, "actor", string_schema(64), FALSE);
      property(s, "include_image", schema("boolean"), FALSE);
    }
    if (!strcmp(t->name, "create_canvas"))
      property(s, "name", string_schema(4096), FALSE);
    if (!strcmp(t->name, "open_canvas"))
      property(s, "path", string_schema(4096), TRUE);
    if (!strcmp(t->name, "compose_html") || !strcmp(t->name, "inspect_html") ||
        !strcmp(t->name, "detach_html"))
      property(s, "page_id", string_schema(128),
               strcmp(t->name, "compose_html") != 0);
    if (!strcmp(t->name, "compose_html")) {
      property(s, "html", string_schema(LD_MAX_HTML_SOURCE), TRUE);
      property(s, "profile", enum_schema("native-1 native-2"), FALSE);
      property(s, "x", numeric("number", -1000000, 1000000), FALSE);
      property(s, "y", numeric("number", -1000000, 1000000), FALSE);
      property(s, "width", numeric("number", 1, 10000), FALSE);
      property(s, "resume", schema("boolean"), FALSE);
      property(s, "dry_run", schema("boolean"), FALSE);
    }
    if (!strcmp(t->name, "inspect_canvas")) {
      property(s, "scope", scope_schema(), FALSE);
      property(s, "role", string_schema(64), FALSE);
      default_number(s, "offset", numeric("integer", 0, LD_MAX_OBJECTS), 0);
      default_number(s, "limit", numeric("integer", 1, 200), 50);
      property(s, "include_text_metrics", schema("boolean"), FALSE);
      JsonNode *check = object_schema();
      property(check, "from_id", string_schema(128), TRUE);
      property(check, "to_id", string_schema(128), TRUE);
      property(check, "from_box", enum_schema("text_ink object_bounds"), FALSE);
      property(check, "to_box", enum_schema("text_ink object_bounds"), FALSE);
      property(check, "axis", enum_schema("x y"), TRUE);
      property(check, "min_gap", numeric("number", -1000000, 1000000), TRUE);
      property(s, "spacing_checks", array_schema(check, 100), FALSE);
    }
    if (!strcmp(t->name, "inspect_canvas") ||
        !strcmp(t->name, "export_canvas") || !strcmp(t->name, "focus_canvas")) {
      if (strcmp(t->name, "inspect_canvas"))
        property(s, "scope", scope_schema(), FALSE);
    }
    if (!strcmp(t->name, "apply_edits")) {
      property(s, "commands", commands_schema(), TRUE);
      property(s, "preview_changes", schema("boolean"), FALSE);
      property(s, "scope", scope_schema(), FALSE);
    }
    if (!strcmp(t->name, "apply_edits") || !strcmp(t->name, "compose") ||
        !strcmp(t->name, "arrange") || !strcmp(t->name, "style"))
      property(s, "dry_run", schema("boolean"), FALSE);
    if (!strcmp(t->name, "compose")) {
      JsonNode *item = object_schema();
      property(item, "id", string_schema(112), TRUE);
      property(item, "kind", enum_schema("primitive button input card"), TRUE);
      property(item, "shape", shape_schema(TRUE), FALSE);
      property(item, "screen", string_schema(128), FALSE);
      property(item, "label", string_schema(16384), FALSE);
      property(item, "placeholder", string_schema(16384), FALSE);
      property(item, "body", string_schema(16384), FALSE);
      const char *dims[] = {"x", "y", "w", "h", NULL};
      for (int j = 0; dims[j]; j++)
        property(item, dims[j], numeric("number", -1000000, 1000000), FALSE);
      property(item, "style", visual_schema(), FALSE);
      property(item, "text_style", visual_schema(), FALSE);
      JsonNode *items = array_schema(item, 1000);
      json_object_set_int_member(json_node_get_object(items), "minItems", 1);
      property(s, "items", items, TRUE);
      property(s, "layout", layout_schema(TRUE), FALSE);
    }
    if (!strcmp(t->name, "arrange") || !strcmp(t->name, "style"))
      property(s, "targets", targets_schema(), TRUE);
    if (!strcmp(t->name, "arrange"))
      property(s, "layout", layout_schema(FALSE), TRUE);
    if (!strcmp(t->name, "style"))
      property(s, "changes", visual_schema(), TRUE);
    if (!strcmp(t->name, "get_history")) {
      property(s, "diff", schema("boolean"), FALSE);
      property(s, "offset", numeric("integer", 0, 199), FALSE);
      property(s, "limit", numeric("integer", 1, 100), FALSE);
    }
    if (!strcmp(t->name, "export_canvas")) {
      property(s, "output", string_schema(4096), TRUE);
      property(s, "format", enum_schema("svg png text"), FALSE);
      property(s, "theme", enum_schema("dark light"), FALSE);
      property(s, "background", string_schema(16), FALSE);
      property(s, "scale", numeric("integer", 1, 2), FALSE);
      property(s, "title", string_schema(256), FALSE);
      property(s, "legend", string_schema(512), FALSE);
      property(s, "frame", schema("boolean"), FALSE);
      property(s, "columns", numeric("integer", 40, 240), FALSE);
      property(s, "ascii", schema("boolean"), FALSE);
      property(s, "fenced", schema("boolean"), FALSE);
      property(
          s, "wrapper",
          enum_schema(
              "none star star-filled triple-quotes hash slash three-slashes "
              "dash apostrophe backticks four-spaces semicolon"),
          FALSE);
    }
    if (!strcmp(t->name, "start_preview"))
      property(s, "frame_id", string_schema(128), FALSE);
    if (!strcmp(t->name, "activate_preview_control")) {
      property(s, "control_id", string_schema(128), TRUE);
      property(s, "preview_revision",
               numeric("integer", 0, 9007199254740991.), TRUE);
    }
    if (!strcmp(t->name, "preview_back") || !strcmp(t->name, "exit_preview"))
      property(s, "preview_revision",
               numeric("integer", 0, 9007199254740991.), TRUE);
    JsonNode *example = json_object_node();
    JsonObject *example_args = json_node_get_object(example);
    if (strcmp(t->name, "list_canvases") && strcmp(t->name, "create_canvas") &&
        strcmp(t->name, "open_canvas")) {
      JsonObject *ref = json_object_new();
      json_object_set_string_member(ref, "session",
                                    "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa");
      json_object_set_string_member(ref, "document",
                                    "DOCUMENT_ID_FROM_INSPECTION");
      json_object_set_int_member(ref, "generation", 0);
      json_object_set_int_member(ref, "revision", 0);
      json_object_set_object_member(example_args, "canvas", ref);
    }
    if (!strcmp(t->name, "create_canvas"))
      json_object_set_string_member(example_args, "name", "Design draft");
    if (!strcmp(t->name, "open_canvas"))
      json_object_set_string_member(example_args, "path",
                                    "/absolute/path/drawing.ldv.json");
    if (!strcmp(t->name, "compose_html")) {
      json_object_set_string_member(
          example_args, "html",
          "<html><body style=\"background:#ffffff;padding:24px\"><h1 "
          "id=\"title\">Design draft</h1><button id=\"submit\" "
          "style=\"background:#2563eb;color:#ffffff;height:48px;border-radius:"
          "16px\">Continue</button></body></html>");
      json_object_set_double_member(example_args, "x", 0);
      json_object_set_double_member(example_args, "y", 0);
      json_object_set_double_member(example_args, "width", 360);
    }
    if (!strcmp(t->name, "inspect_html") || !strcmp(t->name, "detach_html"))
      json_object_set_string_member(example_args, "page_id",
                                    "PAGE_ID_FROM_COMPOSITION");
    if (!strcmp(t->name, "compose")) {
      JsonNode *items = json_parse(
          "[{\"id\":\"email\",\"kind\":\"input\",\"label\":\"Email\"},{\"id\":"
          "\"submit\",\"kind\":\"button\",\"label\":\"Sign in\"}]",
          NULL);
      json_object_set_member(example_args, "items", items);
      JsonObject *layout = json_object_new();
      json_object_set_string_member(layout, "mode", "column");
      json_object_set_object_member(example_args, "layout", layout);
    }
    if (!strcmp(t->name, "apply_edits"))
      json_object_set_member(
          example_args, "commands",
          json_parse("[{\"op\":\"create\",\"shape\":{\"id\":\"note\",\"type\":"
                     "\"text\",\"label\":\"Hello\",\"w\":240,\"h\":40}}]",
                     NULL));
    if (!strcmp(t->name, "arrange") || !strcmp(t->name, "style"))
      json_object_set_member(
          example_args, "targets",
          json_parse("[{\"group\":\"email\"},{\"group\":\"submit\"}]", NULL));
    if (!strcmp(t->name, "arrange"))
      json_object_set_member(example_args, "layout",
                             json_parse("{\"mode\":\"row\",\"gap\":24}", NULL));
    if (!strcmp(t->name, "style"))
      json_object_set_member(example_args, "changes",
                             json_parse("{\"font_size\":16}", NULL));
    if (!strcmp(t->name, "export_canvas"))
      json_object_set_string_member(example_args, "output",
                                    "/tmp/sidesketch-design.svg");
    if (!strcmp(t->name, "start_preview"))
      json_object_set_string_member(example_args, "frame_id", "screen-home");
    if (!strcmp(t->name, "activate_preview_control")) {
      json_object_set_string_member(example_args, "control_id", "btn-next");
      json_object_set_int_member(example_args, "preview_revision", 1);
    }
    if (!strcmp(t->name, "preview_back") || !strcmp(t->name, "exit_preview"))
      json_object_set_int_member(example_args, "preview_revision", 2);
    JsonArray *examples = json_array_new();
    json_array_add_element(examples, example);
    if (!strcmp(t->name, "apply_edits")) {
      JsonNode *minimal_frame = json_node_copy(example);
      json_object_set_member(
          json_node_get_object(minimal_frame), "commands",
          json_parse("[{\"op\":\"create\",\"shape\":{\"id\":\"screen-home\","
                     "\"type\":\"frame\",\"label\":\"Home\",\"x\":0,\"y\":0,"
                     "\"w\":390,\"h\":844,\"prototype_start\":true}}]",
                     NULL));
      json_array_add_element(examples, minimal_frame);
      JsonNode *styled_frame = json_node_copy(example);
      json_object_set_member(
          json_node_get_object(styled_frame), "commands",
          json_parse(
              "[{\"op\":\"create\",\"shape\":{\"id\":\"screen-styled\","
              "\"type\":\"frame\",\"label\":\"Styled Screen\",\"x\":460,"
              "\"y\":0,\"w\":390,\"h\":844,\"fill\":\"#f8fafc\","
              "\"fill_opacity\":1,\"stroke\":\"#cbd5e1\",\"stroke_opacity\":1,"
              "\"width\":1}}]",
              NULL));
      json_array_add_element(examples, styled_frame);
    }
    json_object_set_array_member(json_node_get_object(s), "examples", examples);
    json_object_set_member(o, "inputSchema", s);
    JsonObject *annotations = json_object_new();
    json_object_set_boolean_member(annotations, "readOnlyHint", !t->mutation);
    json_object_set_boolean_member(
        annotations, "destructiveHint",
        !strcmp(t->name, "apply_edits") || !strcmp(t->name, "undo") ||
            !strcmp(t->name, "redo") || !strcmp(t->name, "export_canvas") ||
            !strcmp(t->name, "arrange") || !strcmp(t->name, "style") ||
            !strcmp(t->name, "save_canvas"));
    json_object_set_boolean_member(annotations, "openWorldHint", FALSE);
    json_object_set_object_member(o, "annotations", annotations);
    json_array_add_element(json_node_get_array(catalog), entry);
  }
  return catalog;
}
static gboolean validate_value(JsonNode *n, JsonObject *s, const char *path,
                               GError **error) {
  if (json_object_has_member(s, "const")) {
    JsonNode *expected = json_object_get_member(s, "const");
    char *ea = json_string(expected, FALSE), *eb = json_string(n, FALSE);
    gboolean same = !strcmp(ea, eb);
    if (!same)
      fail(error, "%s must be %s (got %s)", path, ea, eb);
    g_free(ea);
    g_free(eb);
    if (!same)
      return FALSE;
  }
  if (json_object_has_member(s, "not")) {
    JsonObject *not_obj = json_object_get_object_member(s, "not");
    GError *probe = NULL;
    gboolean matched = validate_value(n, not_obj, path, &probe);
    g_clear_error(&probe);
    if (matched) {
      if (json_object_has_member(not_obj, "required")) {
        JsonArray *req = json_object_get_array_member(not_obj, "required");
        if (json_array_get_length(req) == 1) {
          const char *field = json_array_get_string_element(req, 0);
          const char *shape_type =
              JSON_NODE_HOLDS_OBJECT(n)
                  ? jstr(json_node_get_object(n), "type", "")
                  : "";
          if (*shape_type)
            return fail(error, "%s.%s is not allowed for shape type '%s'", path,
                        field, shape_type);
          return fail(error, "%s.%s is not allowed here", path, field);
        }
      }
      return fail(error, "%s violates a schema restriction", path);
    }
  }
  if (json_object_has_member(s, "if") && json_object_has_member(s, "then")) {
    GError *probe = NULL;
    gboolean cond = validate_value(
        n, json_object_get_object_member(s, "if"), path, &probe);
    g_clear_error(&probe);
    if (cond && !validate_value(n, json_object_get_object_member(s, "then"),
                                path, error))
      return FALSE;
  }
  if (json_object_has_member(s, "anyOf")) {
    JsonArray *choices = json_object_get_array_member(s, "anyOf");
    for (guint i = 0; i < json_array_get_length(choices); i++) {
      GError *candidate = NULL;
      gboolean ok = validate_value(n, json_array_get_object_element(choices, i),
                                   path, &candidate);
      g_clear_error(&candidate);
      if (ok)
        return TRUE;
    }
    return fail(error, "%s does not match an accepted value", path);
  }
  const char *type = jstr(s, "type", "");
  if (!strcmp(type, "null"))
    return JSON_NODE_HOLDS_NULL(n) ? TRUE
                                   : fail(error, "%s must be null", path);
  GType actual =
      JSON_NODE_HOLDS_VALUE(n) ? json_node_get_value_type(n) : G_TYPE_INVALID;
  gboolean num = actual == G_TYPE_INT64 || actual == G_TYPE_DOUBLE;
  if ((*type) &&
      ((!strcmp(type, "object") && !JSON_NODE_HOLDS_OBJECT(n)) ||
       (!strcmp(type, "array") && !JSON_NODE_HOLDS_ARRAY(n)) ||
       (!strcmp(type, "string") && actual != G_TYPE_STRING) ||
       (!strcmp(type, "boolean") && actual != G_TYPE_BOOLEAN) ||
       ((!strcmp(type, "number") || !strcmp(type, "integer")) && !num)))
    return fail(error, "%s must be %s", path, type);
  if ((!strcmp(type, "object") ||
       (!*type && JSON_NODE_HOLDS_OBJECT(n) &&
        (json_object_has_member(s, "properties") ||
         json_object_has_member(s, "required"))))) {
    if (!JSON_NODE_HOLDS_OBJECT(n))
      return fail(error, "%s must be object", path);
    JsonObject *o = json_node_get_object(n);
    JsonObject *props = json_object_has_member(s, "properties")
                            ? json_object_get_object_member(s, "properties")
                            : NULL;
    JsonArray *required = json_object_has_member(s, "required")
                              ? json_object_get_array_member(s, "required")
                              : NULL;
    gboolean forbid_extra =
        json_object_has_member(s, "additionalProperties") &&
        !jbool(s, "additionalProperties", TRUE);
    for (guint i = 0; required && i < json_array_get_length(required); i++) {
      const char *key = json_array_get_string_element(required, i);
      if (!json_object_has_member(o, key))
        return fail(error, "%s.%s is required", path, key);
    }
    GList *keys = json_object_get_members(o);
    for (GList *l = keys; l; l = l->next) {
      const char *key = l->data;
      if (!props || !json_object_has_member(props, key)) {
        if (forbid_extra) {
          char *nested = g_strdup_printf("%s.%s", path, key);
          fail(error, "Unknown field: %s", nested);
          g_free(nested);
          g_list_free(keys);
          return FALSE;
        }
        continue;
      }
      char *nested = g_strdup_printf("%s.%s", path, key);
      gboolean ok = validate_value(json_object_get_member(o, key),
                                   json_object_get_object_member(props, key),
                                   nested, error);
      g_free(nested);
      if (!ok) {
        g_list_free(keys);
        return FALSE;
      }
    }
    g_list_free(keys);
  } else if (!strcmp(type, "array")) {
    JsonArray *a = json_node_get_array(n);
    guint length = json_array_get_length(a);
    if (length < jnum(s, "minItems", 0) || length > jnum(s, "maxItems", 10000))
      return fail(error, "%s has an invalid item count", path);
    for (guint i = 0; i < length; i++) {
      char *nested = g_strdup_printf("%s[%u]", path, i);
      gboolean ok = validate_value(json_array_get_element(a, i),
                                   json_object_get_object_member(s, "items"),
                                   nested, error);
      g_free(nested);
      if (!ok)
        return FALSE;
    }
  } else if (num) {
    double value = json_node_get_double(n);
    if (!isfinite(value) || value < jnum(s, "minimum", -G_MAXDOUBLE) ||
        value > jnum(s, "maximum", G_MAXDOUBLE) ||
        (!strcmp(type, "integer") && floor(value) != value))
      return fail(error, "%s is outside its numeric range", path);
  } else if (!strcmp(type, "string")) {
    const char *value = json_node_get_string(n);
    /* Byte bounds deliberately match the native document's limits. */
    if (strlen(value) > jnum(s, "maxLength", G_MAXINT) ||
        !g_utf8_validate(value, -1, NULL))
      return fail(error, "%s exceeds its UTF-8 byte limit", path);
    if (json_object_has_member(s, "pattern") &&
        !g_regex_match_simple(jstr(s, "pattern", ""), value, 0, 0))
      return fail(error, "%s must match %s", path, jstr(s, "pattern", ""));
    if (json_object_has_member(s, "enum")) {
      JsonArray *a = json_object_get_array_member(s, "enum");
      gboolean found = FALSE;
      for (guint i = 0; i < json_array_get_length(a); i++)
        if (!strcmp(value, json_array_get_string_element(a, i)))
          found = TRUE;
      if (!found)
        return fail(error, "%s has an unknown value: %s", path, value);
    }
  }
  if (json_object_has_member(s, "allOf")) {
    JsonArray *all = json_object_get_array_member(s, "allOf");
    for (guint i = 0; i < json_array_get_length(all); i++) {
      if (!validate_value(n, json_array_get_object_element(all, i), path,
                          error))
        return FALSE;
    }
  }
  return TRUE;
}
gboolean agent_validate(const char *tool, JsonObject *args, GError **error) {
  JsonNode *catalog = agent_catalog(), *wrapped = json_object_node();
  json_node_take_object(wrapped, json_object_ref(args));
  JsonArray *a = json_node_get_array(catalog);
  gboolean ok = FALSE, found = FALSE;
  for (guint i = 0; i < json_array_get_length(a); i++) {
    JsonObject *entry = json_array_get_object_element(a, i);
    if (!strcmp(tool, jstr(entry, "name", ""))) {
      found = TRUE;
      ok = validate_value(wrapped,
                          json_object_get_object_member(entry, "inputSchema"),
                          "arguments", error);
      break;
    }
  }
  if (!found)
    fail(error, "Unknown tool: %s", tool);
  json_node_free(wrapped);
  json_node_free(catalog);
  return ok;
}
static void patch_object(JsonObject *dest, JsonObject *patch) {
  if (!patch)
    return;
  GList *keys = json_object_get_members(patch);
  for (GList *l = keys; l; l = l->next)
    json_object_set_member(
        dest, l->data, json_node_copy(json_object_get_member(patch, l->data)));
  g_list_free(keys);
}
static gboolean attached(Shape *s) {
  return (!strcmp(s->type, "arrow") || !strcmp(s->type, "line")) &&
         (*s->from || *s->to);
}
typedef struct {
  GPtrArray *members;
  double x, y, w, h;
} Item;
static void item_free(Item *i) {
  g_ptr_array_unref(i->members);
  g_free(i);
}
static GPtrArray *collect(Doc *doc, JsonArray *targets, gboolean layout,
                          GError **error) {
  GPtrArray *items = g_ptr_array_new_with_free_func((GDestroyNotify)item_free);
  GHashTable *seen = g_hash_table_new(g_str_hash, g_str_equal);
  for (guint i = 0; i < json_array_get_length(targets); i++) {
    JsonObject *t = json_array_get_object_element(targets, i);
    const char *id = jstr(t, "id", ""), *group = jstr(t, "group", "");
    if ((!*id) == (!*group)) {
      fail(error, "targets[%u] requires exactly one nonempty id or group", i);
      goto bad;
    }
    Item *item = g_new0(Item, 1);
    item->members = g_ptr_array_new();
    g_ptr_array_add(items, item);
    gboolean first = TRUE;
    for (guint k = 0; k < doc->shapes->len; k++) {
      Shape *s = g_ptr_array_index(doc->shapes, k);
      if ((*id && strcmp(s->id, id)) || (*group && strcmp(s->parent, group)))
        continue;
      if (g_hash_table_contains(seen, s->id)) {
        fail(error, "Object selected more than once: %s", s->id);
        goto bad;
      }
      g_hash_table_add(seen, s->id);
      g_ptr_array_add(item->members, s);
      if (layout && attached(s))
        continue;
      double x, y, w, h;
      shape_bounds(doc, s, &x, &y, &w, &h);
      if (first) {
        item->x = x;
        item->y = y;
        item->w = w;
        item->h = h;
        first = FALSE;
      } else {
        double right = MAX(item->x + item->w, x + w),
               bottom = MAX(item->y + item->h, y + h);
        item->x = MIN(item->x, x);
        item->y = MIN(item->y, y);
        item->w = right - item->x;
        item->h = bottom - item->y;
      }
    }
    if (!item->members->len || (layout && first)) {
      fail(error, "Target missing or contains only attached connectors: %s",
           *id ? id : group);
      goto bad;
    }
  }
  g_hash_table_unref(seen);
  return items;
bad:
  g_hash_table_unref(seen);
  g_ptr_array_unref(items);
  return NULL;
}
static double alignment(const char *a) {
  return !strcmp(a, "center") ? .5 : !strcmp(a, "end") ? 1 : 0;
}
static gint compare_items(gconstpointer aa, gconstpointer bb, gpointer data) {
  Item *a = *(Item *const *)aa, *b = *(Item *const *)bb;
  double av = data ? a->y : a->x, bv = data ? b->y : b->x;
  return av < bv ? -1 : av > bv ? 1 : 0;
}
static gboolean layout_items(GPtrArray *items, JsonObject *l,
                             JsonArray *commands, gboolean inplace,
                             GError **error) {
  if (!items->len)
    return fail(error, "Layout requires at least one item");
  double x = G_MAXDOUBLE, y = G_MAXDOUBLE, right = -G_MAXDOUBLE,
         bottom = -G_MAXDOUBLE, mw = 0, mh = 0, total = 0;
  const char *mode = jstr(l, "mode", ""), *axis = jstr(l, "axis", "x");
  gboolean vertical = !strcmp(axis, "y");
  for (guint i = 0; i < items->len; i++) {
    Item *it = g_ptr_array_index(items, i);
    x = MIN(x, it->x);
    y = MIN(y, it->y);
    right = MAX(right, it->x + it->w);
    bottom = MAX(bottom, it->y + it->h);
    mw = MAX(mw, it->w);
    mh = MAX(mh, it->h);
    total += vertical ? it->h : it->w;
  }
  double ox = jnum(l, "x", x), oy = jnum(l, "y", y), gap = jnum(l, "gap", 16),
         cursor = 0;
  int columns = jnum(l, "columns", ceil(sqrt(items->len)));
  double factor = alignment(jstr(l, "alignment", "start"));
  if (!strcmp(mode, "distribute")) {
    if (items->len < 3)
      return fail(error, "Distribution needs at least three items");
    gap = ((vertical ? bottom - y : right - x) - total) / (items->len - 1);
    if (gap < 0)
      return fail(error, "Distribution would overlap; use row or column layout "
                         "with a positive gap");
    g_ptr_array_sort_with_data(items, compare_items,
                               vertical ? GINT_TO_POINTER(1) : NULL);
  }
  for (guint i = 0; i < items->len; i++) {
    Item *it = g_ptr_array_index(items, i);
    double nx = it->x, ny = it->y;
    if (!strcmp(mode, "row")) {
      nx = ox + cursor;
      ny = oy + (mh - it->h) * factor;
      cursor += it->w + gap;
    } else if (!strcmp(mode, "column")) {
      nx = ox + (mw - it->w) * factor;
      ny = oy + cursor;
      cursor += it->h + gap;
    } else if (!strcmp(mode, "grid")) {
      nx = ox + (i % columns) * (mw + gap);
      ny = oy + (i / columns) * (mh + gap);
    } else if (!strcmp(mode, "align")) {
      if (vertical)
        ny = y + (bottom - y - it->h) * factor;
      else
        nx = x + (right - x - it->w) * factor;
    } else if (!strcmp(mode, "distribute")) {
      if (vertical)
        ny = y + cursor;
      else
        nx = x + cursor;
      cursor += (vertical ? it->h : it->w) + gap;
    } else
      return fail(error, "Unknown layout mode");
    double dx = nx - it->x, dy = ny - it->y;
    for (guint k = 0; k < it->members->len; k++) {
      Shape *s = g_ptr_array_index(it->members, k);
      if (attached(s))
        continue;
      if (inplace) {
        s->x += dx;
        s->y += dy;
        for (guint p = 0; p < s->points->len; p++) {
          Point *point = &g_array_index(s->points, Point, p);
          point->x += dx;
          point->y += dy;
        }
      } else if (dx || dy) {
        JsonNode *n = json_object_node();
        JsonObject *o = json_node_get_object(n);
        json_object_set_string_member(o, "op", "move");
        json_object_set_string_member(o, "id", s->id);
        json_object_set_double_member(o, "dx", dx);
        json_object_set_double_member(o, "dy", dy);
        json_object_set_int_member(o, "expected_revision", s->rev);
        json_array_add_element(commands, n);
      }
    }
  }
  return TRUE;
}
static Shape *part(const char *id, const char *suffix, const char *type,
                   double x, double y, double w, double h, const char *label) {
  Shape *s = shape_new(type, x, y, w, h);
  shape_string_take(&s->id, *suffix ? g_strconcat(id, "/", suffix, NULL)
                                    : g_strdup(id));
  shape_string_set(&s->parent, id);
  shape_string_set(&s->label, label);
  shape_string_set(&s->stroke, !strcmp(type, "text") ? "#edf2f8" : "#3a4452");
  if (strcmp(type, "text")) {
    shape_string_set(&s->fill, "#252c37");
    s->fill_opacity = 1;
  }
  return s;
}
static gboolean add_recipe(GPtrArray *shapes, JsonObject *item,
                           GError **error) {
  const char *kind = jstr(item, "kind", ""), *id = jstr(item, "id", ""),
             *label = jstr(item, "label", "");
  double x = jnum(item, "x", 0), y = jnum(item, "y", 0),
         w = jnum(item, "w", !strcmp(kind, "button") ? 160 : 320),
         h = jnum(item, "h",
                  !strcmp(kind, "button")  ? 44
                  : !strcmp(kind, "input") ? 76
                                           : 180);
  if (!*id)
    return fail(error, "Recipe id must not be empty");
  guint start = shapes->len;
  if (!strcmp(kind, "primitive")) {
    if (!json_object_has_member(item, "shape"))
      return fail(error, "Primitive requires shape");
    JsonNode *n = json_node_copy(json_object_get_member(item, "shape"));
    JsonObject *o = json_node_get_object(n);
    json_object_set_string_member(o, "id", id);
    const char *dims[] = {"x", "y", "w", "h", NULL};
    for (int i = 0; dims[i]; i++)
      if (json_object_has_member(item, dims[i]))
        json_object_set_member(
            o, dims[i], json_node_copy(json_object_get_member(item, dims[i])));
    Shape *s = shape_parse(o, error);
    json_node_free(n);
    if (!s)
      return FALSE;
    g_ptr_array_add(shapes, s);
  } else if (!strcmp(kind, "button")) {
    Shape *s = part(id, "", "rounded", x, y, w, h, *label ? label : "Button");
    s->padding = 10;
    s->bold = TRUE;
    shape_string_set(&s->fill, "#79e3bd");
    shape_string_set(&s->stroke, "#79e3bd");
    shape_string_set(&s->text_color, "auto");
    g_ptr_array_add(shapes, s);
  } else if (!strcmp(kind, "input")) {
    if (w < 25 || h < 76)
      return fail(error, "Labeled input needs w>=25 and h>=76");
    g_ptr_array_add(shapes, part(id, "", "rounded", x, y + 32, w, h - 32, ""));
    g_ptr_array_add(shapes, part(id, "label", "text", x, y, w, 24,
                                 *label ? label : "Label"));
    Shape *value = part(id, "value", "text", x + 12, y + 42, w - 24, h - 52,
                        jstr(item, "placeholder", "Enter text"));
    shape_string_set(&value->stroke, "#a2afbf");
    g_ptr_array_add(shapes, value);
  } else if (!strcmp(kind, "card")) {
    if (w < 33 || h < 69)
      return fail(error, "Card needs w>=33 and h>=69");
    g_ptr_array_add(shapes, part(id, "", "rounded", x, y, w, h, ""));
    Shape *title = part(id, "title", "text", x + 16, y + 16, w - 32, 32,
                        *label ? label : "Card title");
    title->font_size = 18;
    title->bold = TRUE;
    g_ptr_array_add(shapes, title);
    g_ptr_array_add(shapes, part(id, "body", "text", x + 16, y + 52, w - 32,
                                 h - 68, jstr(item, "body", "Card content")));
  } else
    return fail(error, "Unknown recipe");
  for (guint i = start; i < shapes->len; i++) {
    Shape *s = g_ptr_array_index(shapes, i);
    JsonNode *n = shape_json(s);
    JsonObject *o = json_node_get_object(n);
    if (json_object_has_member(item, "screen"))
      json_object_set_string_member(o, "screen", jstr(item, "screen", ""));
    if (json_object_has_member(item, "style")) {
      JsonObject *style = json_object_get_object_member(item, "style");
      if (i == start)
        patch_object(o, style);
      else {
        const char *keys[] = {"font",  "font_size", "bold",    "text_color",
                              "align", "valign",    "padding", "line_height",
                              "fit",   NULL};
        for (int k = 0; keys[k]; k++)
          if (json_object_has_member(style, keys[k]))
            json_object_set_member(
                o, keys[k],
                json_node_copy(json_object_get_member(style, keys[k])));
        if (json_object_has_member(style, "fill") &&
            !json_object_has_member(style, "text_color")) {
          JsonNode *facts =
              shape_render_facts(NULL, g_ptr_array_index(shapes, start));
          json_object_set_string_member(
              o, "text_color",
              jstr(json_node_get_object(facts), "text_color", "#edf2f8"));
          json_node_free(facts);
        }
      }
    }
    if (json_object_has_member(item, "text_style") &&
        (!strcmp(s->type, "text") || !strcmp(kind, "button")))
      patch_object(o, json_object_get_object_member(item, "text_style"));
    Shape *valid = shape_parse(o, error);
    json_node_free(n);
    if (!valid)
      return FALSE;
    shape_free(s);
    g_ptr_array_index(shapes, i) = valid;
  }
  return TRUE;
}
JsonArray *agent_compile(Doc *doc, const char *tool, JsonObject *args,
                         GError **error) {
  JsonArray *out = json_array_new();
  if (!strcmp(tool, "apply_edits")) {
    JsonArray *input = json_object_get_array_member(args, "commands");
    GHashTable *revisions =
        g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    for (guint i = 0; i < json_array_get_length(input); i++) {
      JsonNode *n = json_node_copy(json_array_get_element(input, i));
      JsonObject *o = json_node_get_object(n);
      const char *op = jstr(o, "op", ""), *id = jstr(o, "id", "");
      if (!strcmp(op, "create")) {
        JsonObject *shape = json_object_has_member(o, "shape")
                                ? json_object_get_object_member(o, "shape")
                                : NULL;
        if (shape && *jstr(shape, "id", "")) {
          guint64 *revision = g_new(guint64, 1);
          *revision = jnum(shape, "revision", 1);
          g_hash_table_replace(revisions, g_strdup(jstr(shape, "id", "")),
                               revision);
        }
      } else {
        guint64 *revision = g_hash_table_lookup(revisions, id);
        if (!revision) {
          revision = g_new(guint64, 1);
          Shape *s = doc_find(doc, id);
          *revision = s ? s->rev : 0;
          g_hash_table_insert(revisions, g_strdup(id), revision);
        }
        if (!json_object_has_member(o, "expected_revision"))
          json_object_set_int_member(o, "expected_revision", *revision);
        if (!strcmp(op, "delete"))
          *revision = 0;
      }
      json_array_add_element(out, n);
    }
    g_hash_table_unref(revisions);
  } else if (!strcmp(tool, "compose")) {
    GPtrArray *shapes =
        g_ptr_array_new_with_free_func((GDestroyNotify)shape_free);
    JsonArray *items = json_object_get_array_member(args, "items"),
              *targets = json_array_new();
    gboolean ok = TRUE;
    for (guint i = 0; i < json_array_get_length(items); i++) {
      JsonObject *item = json_array_get_object_element(items, i);
      if (!add_recipe(shapes, item, error)) {
        ok = FALSE;
        break;
      }
      gboolean primitive = !strcmp(jstr(item, "kind", ""), "primitive");
      if (!primitive || !attached(g_ptr_array_index(shapes, shapes->len - 1))) {
        JsonObject *t = json_object_new();
        json_object_set_string_member(t, primitive ? "id" : "group",
                                      jstr(item, "id", ""));
        json_array_add_object_element(targets, t);
      }
      if (shapes->len > 1000) {
        ok = fail(error, "Recipe expansion exceeds 1000 commands; split into "
                         "explicit transactions");
        break;
      }
    }
    if (ok && json_object_has_member(args, "layout")) {
      Doc view = *doc;
      view.shapes = shapes;
      GPtrArray *layout = collect(&view, targets, TRUE, error);
      ok = layout &&
           layout_items(layout, json_object_get_object_member(args, "layout"),
                        out, TRUE, error);
      if (layout)
        g_ptr_array_unref(layout);
    }
    if (ok)
      for (guint i = 0; i < shapes->len; i++)
        json_array_add_element(out,
                               command_create(g_ptr_array_index(shapes, i)));
    json_array_unref(targets);
    g_ptr_array_unref(shapes);
    if (!ok)
      goto bad;
  } else {
    gboolean arrange = !strcmp(tool, "arrange");
    GPtrArray *items = collect(
        doc, json_object_get_array_member(args, "targets"), arrange, error);
    if (!items)
      goto bad;
    gboolean ok = TRUE;
    if (arrange)
      ok = layout_items(items, json_object_get_object_member(args, "layout"),
                        out, FALSE, error);
    else
      for (guint i = 0; i < items->len; i++) {
        Item *item = g_ptr_array_index(items, i);
        for (guint k = 0; k < item->members->len; k++) {
          Shape *s = g_ptr_array_index(item->members, k);
          JsonNode *n = json_object_node();
          JsonObject *o = json_node_get_object(n);
          json_object_set_string_member(o, "op", "update");
          json_object_set_string_member(o, "id", s->id);
          json_object_set_int_member(o, "expected_revision", s->rev);
          json_object_set_member(
              o, "changes",
              json_node_copy(json_object_get_member(args, "changes")));
          json_array_add_element(out, n);
        }
      }
    g_ptr_array_unref(items);
    if (!ok)
      goto bad;
  }
  if (json_array_get_length(out) > 1000) {
    fail(error, "Expanded action exceeds 1000 commands; split into explicit "
                "transactions");
    goto bad;
  }
  return out;
bad:
  json_array_unref(out);
  return NULL;
}

/* Read-only scopes share the renderer's real geometry. */
gboolean agent_scope_doc(App *app, Doc *doc, JsonObject *args,
                         ExportOptions *options, GError **error) {
  JsonObject *scope = json_object_has_member(args, "scope")
                          ? json_object_get_object_member(args, "scope")
                          : NULL;
  const char *kind = scope ? jstr(scope, "kind", "document") : "document",
             *id = scope ? jstr(scope, "id", "") : "";
  if (!strcmp(kind, "frame")) {
    Shape *frame = doc_find(doc, id);
    if (!shape_is_frame(frame)) return fail(error, "Frame not found: %s", id);
    options->region = TRUE;
    options->x = frame->x; options->y = frame->y;
    options->w = frame->w; options->h = frame->h;
    return TRUE;
  }
  if (!strcmp(kind, "document"))
    return TRUE;
  options->region = TRUE;
  if (!strcmp(kind, "viewport")) {
    options->x = -app->pan_x / app->zoom;
    options->y = -app->pan_y / app->zoom;
    options->w = app->width / app->zoom;
    options->h = app->height / app->zoom;
  } else if (!strcmp(kind, "region")) {
    const char *keys[] = {"x", "y", "w", "h", NULL};
    for (int i = 0; keys[i]; i++)
      if (!json_object_has_member(scope, keys[i]))
        return fail(error, "scope.%s is required for a region", keys[i]);
    options->x = jnum(scope, "x", 0);
    options->y = jnum(scope, "y", 0);
    options->w = jnum(scope, "w", 0);
    options->h = jnum(scope, "h", 0);
  } else {
    if (!*id)
      return fail(error, "scope.id is required for %s", kind);
    gboolean first = TRUE;
    for (guint i = 0; i < doc->shapes->len; i++) {
      Shape *s = g_ptr_array_index(doc->shapes, i);
      if (!strcmp(kind, "html_page")) {
        HtmlPage *p = doc->html_pages
                          ? g_hash_table_lookup(doc->html_pages, id)
                          : NULL;
        if (!p || !g_hash_table_contains(p->members, s->id))
          continue;
      } else if (strcmp(!strcmp(kind, "group") ? s->parent : s->id, id))
        continue;
      double x, y, w, h;
      shape_bounds(doc, s, &x, &y, &w, &h);
      if (first) {
        options->x = x;
        options->y = y;
        options->w = w;
        options->h = h;
        first = FALSE;
      } else {
        double right = MAX(options->x + options->w, x + w),
               bottom = MAX(options->y + options->h, y + h);
        options->x = MIN(options->x, x);
        options->y = MIN(options->y, y);
        options->w = right - options->x;
        options->h = bottom - options->y;
      }
    }
    if (first)
      return fail(error, "No objects match scope %s", id);
    options->x -= 24;
    options->y -= 24;
    options->w += 48;
    options->h += 48;
  }
  return options->w > 0 && options->h > 0
             ? TRUE
             : fail(error, "Scope has no positive area");
}
static gboolean scope_bounds(App *app, JsonObject *args, ExportOptions *options,
                             GError **error) {
  return agent_scope_doc(app, app->doc, args, options, error);
}
gboolean agent_scope(App *app, JsonObject *args, ExportOptions *options,
                     GError **error) {
  return agent_scope_doc(app, app->doc, args, options, error);
}
gboolean agent_in_scope_doc(App *a, Doc *doc, Shape *s, JsonObject *scope,
                            ExportOptions *opts) {
  (void)a;
  const char *kind = scope ? jstr(scope, "kind", "document") : "document";
  if (!strcmp(kind, "html_page")) {
    HtmlPage *page =
        doc->html_pages
            ? g_hash_table_lookup(doc->html_pages, jstr(scope, "id", ""))
            : NULL;
    return page && g_hash_table_contains(page->members, s->id);
  }
  if (!strcmp(kind, "frame"))
    return !strcmp(s->id, jstr(scope, "id", "")) ||
           !strcmp(s->screen, jstr(scope, "id", ""));
  if (!strcmp(kind, "group"))
    return !strcmp(s->parent, jstr(scope, "id", ""));
  if (!strcmp(kind, "object"))
    return !strcmp(s->id, jstr(scope, "id", ""));
  if (!opts->region)
    return TRUE;
  double x, y, w, h;
  shape_bounds(doc, s, &x, &y, &w, &h);
  return x + w >= opts->x && x <= opts->x + opts->w && y + h >= opts->y &&
         y <= opts->y + opts->h;
}
static gboolean in_scope(App *a, Shape *s, JsonObject *scope,
                         ExportOptions *opts) {
  return agent_in_scope_doc(a, a->doc, s, scope, opts);
}
JsonNode *agent_inspect(App *app, JsonObject *args, JsonNode *state,
                        const char *path, GError **error) {
  ExportOptions opts = {.format = "png",
                        .background = "canvas",
                        .theme = "dark",
                        .scale = 1,
                        .max_pixels = 1000000};
  if (!scope_bounds(app, args, &opts, error))
    return NULL;
  JsonNode *n = json_node_copy(state);
  JsonObject *o = json_node_get_object(n);
  /* Uncommitted strokes are not part of the image. Keep metadata byte-bounded.
   */
  json_object_remove_member(o, "preview");
  const char *bounded[] = {"selection", "locked", NULL};
  for (int k = 0; bounded[k]; k++) {
    JsonArray *a = json_object_get_array_member(o, bounded[k]);
    guint count = json_array_get_length(a);
    if (count > 200) {
      char *key = g_strconcat(bounded[k], "_count", NULL);
      json_object_set_int_member(o, key, count);
      g_free(key);
      while (json_array_get_length(a) > 200)
        json_array_remove_element(a, json_array_get_length(a) - 1);
    }
  }
  JsonObject *ref = json_object_new();
  json_object_set_string_member(ref, "session", jstr(o, "session", ""));
  json_object_set_string_member(ref, "document", app->doc->id);
  json_object_set_int_member(ref, "generation", app->doc->generation);
  json_object_set_int_member(ref, "revision", app->doc->rev);
  json_object_set_object_member(o, "canvas", ref);
  json_object_set_string_member(o, "editor_version", LD_VERSION);
  JsonObject *scope = json_object_has_member(args, "scope")
                          ? json_object_get_object_member(args, "scope")
                          : NULL;
  if (scope)
    json_object_set_object_member(o, "scope", json_object_ref(scope));
  guint offset = jnum(args, "offset", 0), limit = jnum(args, "limit", 50),
        position = 0, returned = 0, bytes = 0;
  gboolean detailed_text = jbool(args, "include_text_metrics", FALSE);
  const char *role_filter = jstr(args, "role", "");
  if (*role_filter)
    json_object_set_string_member(o, "role", role_filter);
  /* Map group parent -> shared_instance root for inherited geometry reporting. */
  GHashTable *shared_roots = g_hash_table_new(g_str_hash, g_str_equal);
  for (guint i = 0; i < app->doc->shapes->len; i++) {
    Shape *sh = g_ptr_array_index(app->doc->shapes, i);
    if (sh->layout && sh->layout->kind == SHAPE_LAYOUT_SHARED_INSTANCE &&
        *sh->parent)
      g_hash_table_insert(shared_roots, sh->parent, sh);
  }
  int next = -1;
  JsonArray *objects = json_array_new(), *warnings = json_array_new(),
            *groups = json_array_new();
  GHashTable *group_map = g_hash_table_new_full(
      g_str_hash, g_str_equal, g_free, (GDestroyNotify)json_object_unref);
  for (guint i = 0; i < app->doc->shapes->len; i++) {
    Shape *s = g_ptr_array_index(app->doc->shapes, i);
    if (!in_scope(app, s, scope, &opts))
      continue;
    if (*role_filter && strcmp(s->role, role_filter) != 0)
      continue;
    guint current = position++;
    if (current < offset || next >= 0)
      continue;
    if (returned >= limit) {
      next = current;
      continue;
    }
    JsonNode *item = shape_json(s);
    JsonObject *so = json_node_get_object(item);
    Shape *sroot = *s->parent ? g_hash_table_lookup(shared_roots, s->parent)
                              : NULL;
    if (sroot && sroot->layout) {
      JsonObject *inh = json_object_new();
      json_object_set_string_member(inh, "template_id",
                                    sroot->layout->template_id);
      json_object_set_string_member(inh, "instance_root_id", sroot->id);
      json_object_set_boolean_member(inh, "is_root", s == sroot);
      json_object_set_string_member(inh, "geometry",
                                    s == sroot ? "size_only"
                                               : "relative_position_and_size");
      json_object_set_object_member(so, "inherited_geometry", inh);
    }
    JsonNode *facts = shape_render_facts_ex(app->doc, s, detailed_text);
    gboolean overflow = jbool(json_node_get_object(facts), "overflow", FALSE);
    json_object_set_member(so, "render", facts);
    double x, y, w, h;
    shape_bounds(app->doc, s, &x, &y, &w, &h);
    JsonObject *bounds = json_object_new();
    json_object_set_double_member(bounds, "x", x);
    json_object_set_double_member(bounds, "y", y);
    json_object_set_double_member(bounds, "w", w);
    json_object_set_double_member(bounds, "h", h);
    json_object_set_object_member(so, "bounds", bounds);
    char *encoded = json_string(item, FALSE);
    gsize length = strlen(encoded);
    g_free(encoded);
    if (bytes + length > 1024 * 1024) {
      json_node_free(item);
      if (!returned) {
        g_hash_table_unref(shared_roots);
        g_hash_table_unref(group_map);
        json_array_unref(objects);
        json_array_unref(warnings);
        json_array_unref(groups);
        json_node_free(n);
        fail(error, "Object exceeds inspection's 1 MiB metadata budget; use "
                    "state --limit 1 without facts");
        return NULL;
      }
      next = current;
      continue;
    }
    bytes += length;
    returned++;
    json_array_add_element(objects, item);
    if (overflow) {
      JsonObject *warning = json_object_new();
      json_object_set_string_member(warning, "id", s->id);
      json_object_set_string_member(warning, "code", "TEXT_OVERFLOW");
      json_object_set_string_member(
          warning, "message",
          "Increase the text box, shorten its label or adjust font/padding");
      json_array_add_object_element(warnings, warning);
    }
    if (*s->parent && !g_hash_table_contains(group_map, s->parent))
      g_hash_table_insert(group_map, g_strdup(s->parent), json_object_new());
  }
  /* Only groups represented on this page; their bounds include every member. */
  for (guint i = 0; i < app->doc->shapes->len; i++) {
    Shape *s = g_ptr_array_index(app->doc->shapes, i);
    JsonObject *g = g_hash_table_lookup(group_map, s->parent);
    if (!g)
      continue;
    double x, y, w, h;
    shape_bounds(app->doc, s, &x, &y, &w, &h);
    int count = jnum(g, "object_count", 0);
    if (count) {
      double gx = jnum(g, "x", 0), gy = jnum(g, "y", 0),
             right = MAX(gx + jnum(g, "w", 0), x + w),
             bottom = MAX(gy + jnum(g, "h", 0), y + h);
      x = MIN(x, gx);
      y = MIN(y, gy);
      w = right - x;
      h = bottom - y;
    }
    json_object_set_string_member(g, "id", s->parent);
    json_object_set_int_member(g, "object_count", count + 1);
    json_object_set_double_member(g, "x", x);
    json_object_set_double_member(g, "y", y);
    json_object_set_double_member(g, "w", w);
    json_object_set_double_member(g, "h", h);
  }
  GHashTableIter it;
  gpointer key, value;
  g_hash_table_iter_init(&it, group_map);
  while (g_hash_table_iter_next(&it, &key, &value))
    json_array_add_object_element(groups, json_object_ref(value));
  g_hash_table_unref(shared_roots);
  g_hash_table_unref(group_map);
  json_object_set_array_member(o, "objects", objects);
  json_object_set_array_member(o, "warnings", warnings);
  json_object_set_array_member(o, "groups", groups);
  json_object_set_int_member(o, "scope_object_count", position);
  json_object_set_int_member(o, "offset", offset);
  json_object_set_int_member(o, "next_offset", next);
  json_object_set_string_member(o, "warnings_scope", "returned_objects");
  json_object_set_string_member(o, "groups_scope",
                                "groups_represented_on_this_page");
  if (json_object_has_member(args, "spacing_checks")) {
    JsonArray *checks = json_object_get_array_member(args, "spacing_checks");
    JsonArray *results = json_array_new();
    for (guint i = 0; i < json_array_get_length(checks); i++) {
      JsonObject *chk = json_array_get_object_element(checks, i);
      const char *from_id = jstr(chk, "from_id", "");
      const char *to_id = jstr(chk, "to_id", "");
      const char *from_box = jstr(chk, "from_box", "object_bounds");
      const char *to_box = jstr(chk, "to_box", "object_bounds");
      const char *axis = jstr(chk, "axis", "y");
      double min_gap = jnum(chk, "min_gap", 0);
      Shape *fs = doc_find(app->doc, from_id);
      Shape *ts = doc_find(app->doc, to_id);
      if (!fs || !in_scope(app, fs, scope, &opts)) {
        json_array_unref(results);
        json_node_free(n);
        fail(error,
             "spacing_checks[%u]: from_id '%s' is missing or outside the "
             "requested scope",
             i, from_id);
        return NULL;
      }
      if (!ts || !in_scope(app, ts, scope, &opts)) {
        json_array_unref(results);
        json_node_free(n);
        fail(error,
             "spacing_checks[%u]: to_id '%s' is missing or outside the "
             "requested scope",
             i, to_id);
        return NULL;
      }
      double fx = 0, fy = 0, fw = 0, fh = 0;
      double tx = 0, ty = 0, tw = 0, th = 0;
      gboolean from_ok = !strcmp(from_box, "text_ink")
                             ? shape_text_ink_bounds(app->doc, fs, &fx, &fy, &fw,
                                                     &fh)
                             : (shape_bounds(app->doc, fs, &fx, &fy, &fw, &fh),
                                TRUE);
      gboolean to_ok = !strcmp(to_box, "text_ink")
                           ? shape_text_ink_bounds(app->doc, ts, &tx, &ty, &tw,
                                                   &th)
                           : (shape_bounds(app->doc, ts, &tx, &ty, &tw, &th),
                              TRUE);
      JsonObject *res = json_object_new();
      json_object_set_string_member(res, "from_id", from_id);
      json_object_set_string_member(res, "to_id", to_id);
      json_object_set_string_member(res, "from_box", from_box);
      json_object_set_string_member(res, "to_box", to_box);
      json_object_set_string_member(res, "axis", axis);
      json_object_set_double_member(res, "min_gap", min_gap);
      if (!from_ok || !to_ok) {
        json_object_set_string_member(res, "status", "missing_ink");
        json_object_set_null_member(res, "gap");
        json_object_set_null_member(res, "below_min_gap");
        JsonArray *missing = json_array_new();
        if (!from_ok)
          json_array_add_string_element(missing, from_id);
        if (!to_ok)
          json_array_add_string_element(missing, to_id);
        json_object_set_array_member(res, "missing_ink_ids", missing);
      } else {
        double gap = !strcmp(axis, "x") ? (tx - (fx + fw)) : (ty - (fy + fh));
        json_object_set_string_member(res, "status", "ok");
        json_object_set_double_member(res, "gap", gap);
        json_object_set_boolean_member(res, "below_min_gap",
                                       gap < min_gap - 1e-9);
      }
      json_array_add_object_element(results, res);
    }
    json_object_set_array_member(o, "spacing_results", results);
  }
  if (jbool(args, "include_image", TRUE)) {
    GError *render_error = NULL;
    Doc view = {0};
    if (scope && !strcmp(jstr(scope, "kind", ""), "frame"))
      view = doc_export_view(app->doc, jstr(scope, "id", ""), NULL);
    gboolean rendered = export_image_options(view.shapes ? &view : app->doc,
                                             path, &opts, &render_error);
    if (view.shapes)
      g_ptr_array_unref(view.shapes);
    if (rendered) {
      g_chmod(path, 0600);
      char *data = NULL;
      gsize length = 0;
      if (g_file_get_contents(path, &data, &length, &render_error)) {
        if (length <= 4 * 1024 * 1024) {
          char *encoded = g_base64_encode((guchar *)data, length);
          JsonObject *image = json_object_new();
          json_object_set_string_member(image, "mimeType", "image/png");
          json_object_set_string_member(image, "data", encoded);
          json_object_set_int_member(image, "revision", app->doc->rev);
          guint32 width, height;
          if (export_png_size(path, &width, &height)) {
            json_object_set_int_member(image, "width", width);
            json_object_set_int_member(image, "height", height);
          }
          json_object_set_object_member(o, "image", image);
          g_free(encoded);
        } else
          fail(&render_error, "Preview exceeds 4 MiB encoding budget");
        g_free(data);
      }
    }
    if (render_error) {
      g_prefix_error(&render_error, "PNG preview unavailable: ");
      json_object_set_string_member(o, "preview_warning",
                                    render_error->message);
      g_clear_error(&render_error);
    }
  }
  return n;
}
