#pragma once
#include "file_io.h"
#include "visual.h"
#include <gio/gunixsocketaddress.h>
#include <gtk/gtk.h>
#include <json-glib/json-glib.h>
#include <math.h>

#define LD_VERSION "1.1.0-dev"
#define LD_MIN_ZOOM 0.00001
#define LD_MAX_ZOOM 8.0
#define LD_MAX_CAMERA 1000000000.0
/* Keep existing drawings and preferences accessible after the SideSketch
 * rename. */
#define LD_STORAGE_ID "lazydraw-desktop"
#define LD_MAX_REQUEST (256 * 1024)
#define LD_MAX_HISTORY (8 * 1024 * 1024)
#define LD_MAX_DOCUMENT (32 * 1024 * 1024)
#define LD_MAX_RASTER (32u * 1024 * 1024)
#define LD_MAX_CLIPBOARD (4u * 1024 * 1024)
#ifndef LD_MAX_OBJECTS
#define LD_MAX_OBJECTS 10000u
#endif
#define LD_MAX_HTML_SOURCE 65536u
#define LD_MAX_HTML_TOTAL (1024u * 1024)
typedef struct HtmlPage {
  gint refs;
  char *id, *hash;
  GBytes *source;
  GHashTable *members; /* immutable native ID -> source element key */
  double x, y, width, height, dpi;
  gboolean paused;
  guint profile;
} HtmlPage;
typedef struct {
  double x, y;
} Point;
typedef enum {
  SHAPE_LAYOUT_NONE = 0,
  SHAPE_LAYOUT_CARD_STACK = 1,
  SHAPE_LAYOUT_SHARED_INSTANCE = 2,
} ShapeLayoutKind;
typedef struct ShapeLayout {
  gint refs;
  ShapeLayoutKind kind;
  double padding, gap;
  char *photo_id, *title_id, *price_id, *quantity_id, *badge_id;
  double badge_offset_x, badge_offset_y;
  char *template_id;
} ShapeLayout;
typedef struct Shape {
  char *id, *type, *label, *stroke, *fill, *parent, *from, *to;
  double x, y, w, h, width;
  gboolean dashed, elbow;
  guint64 rev;
  GArray *points;
  char *font, *text_color, *align, *valign, *fit;
  char *screen, *action, *target, *role;
  gboolean prototype_start;
  double font_size, padding, fill_opacity, line_height;
  gboolean bold;
  GBytes *encoded;
  GBytes *encoded_source;
  Visual *visual, *encoded_visual;
  ShapeLayout *layout, *encoded_layout;
} Shape;
typedef struct {
  GPtrArray *parts; /* immutable GBytes, safe to hand to a save worker */
  gsize size;
  int format;
  gboolean preserve_backup;
  char *doc_id;
} DocSnapshot;
GQuark ld_doc_error_quark(void);
#define LD_DOC_ERROR (ld_doc_error_quark())
enum {
  LD_DOC_ERROR_UNSUPPORTED_VERSION = 1,
};
typedef struct {
  char *before, *after;
  char *actor;
  gsize bytes;
  gint64 timestamp;
  guint64 revision_before, revision_after;
  GHashTable *html_before, *html_after;
} History;
typedef struct Doc {
  char *id, *name, *path, *created;
  GPtrArray *shapes;
  GQueue undo, redo;
  gsize history_bytes;
  guint64 rev, generation;
  gboolean dirty, preserve_backup;
  int lock_fd;
  History *last_change; /* borrowed from undo/redo; no duplicate scene cache */
  guint64 change_revision;
  gboolean last_reverse;
  int format;
  struct Doc *runtime_owner;
  struct Doc *frame_context; /* borrowed clipping context for selection exports */
  GHashTable *by_id, *positions, *groups;
  gboolean has_layouts;
  GHashTable *layout_by_member, *layout_by_group;
  GHashTable *shared_by_template, *shared_by_template_group;
  GPtrArray *indexed_shapes, *frames; /* derived frame IDs/objects, no clones */
  guint indexed_count, frame_count;
  GHashTable *staged, *reordered;
  GHashTable *explicit_geometry, *deleted; /* transaction-only borrowed IDs */
  GHashTable *html_pages; /* lazy; absent for ordinary native drawings */
} Doc;
typedef struct {
  double width, height, font_size, x, y;
  gboolean overflow;
} TextMetrics;
typedef struct {
  guint64 layouts, glyph_draws, placeholders;
} RenderStats;
RenderStats render_stats(void);
typedef struct {
  const char *format, *background, *theme, *title, *legend;
  double x, y, w, h;
  gboolean region, frame;
  int scale, max_pixels;
} ExportOptions;
typedef struct Bridge Bridge;
typedef struct SceneCache SceneCache;
#define LD_FRAME_NAVIGATION 1
typedef struct {
  guint64 slices;
  gint64 work_us, max_slice_us;
} NavigationStats;
typedef struct {
  gint64 last_motion, last_frame;
  NavigationStats stats;
} Navigation;
typedef struct SaveJob SaveJob;
#define LD_OBJECT_NAVIGATOR 1
typedef struct Navigator Navigator;
typedef struct Prototype Prototype;
typedef struct UiShell UiShell;
typedef struct UiInspector UiInspector;
typedef struct UiStart UiStart;
typedef struct UiTheme UiTheme;
typedef struct {
  GMainLoop *loop;
  GtkWidget *window, *area, *status, *zoom_label, *appearance, *toolbar,
      *popover, *html_status;
  GtkWidget *stroke_row, *fill_row, *title_label, *toolbar_toggle;
  Doc *doc;
  Bridge *bridge;
  GHashTable *selection, *locked;
  GPtrArray *drag_shapes;
  Shape *preview;
  char *tool, *stroke, *fill, *last_actor, *settings_path;
  double line_width, zoom, pinch_zoom, pan_x, pan_y, start_x, start_y, mouse_x,
      mouse_y, drag_pan_x, drag_pan_y;
  gboolean dashed, grid, snap, dragging, panning, space, gesture_select;
  gboolean save_failed, syncing, toolbar_hidden, opening;
  int drag_kind, resize_handle;
  int compact;
  guint save_timer, preview_timer, presence_timer, view_timer, raster_timer;
  Navigation navigation;
  guint64 next_generation;
  gint64 last_presence, last_activity;
  guint cleanup_timer;
  Point agent_cursor;
  char *agent_actor;
  char *highlight;
  int width, height;
  SceneCache *scene;
  Navigator *navigator;
  Prototype *prototype;
  UiShell *shell;
  UiInspector *inspector;
  UiStart *start;
  UiTheme *theme;
  gboolean playing, prototype_editing;
  SaveJob *saving;
  gboolean save_pending;
  int renderer_pref;
  int launch_renderer_pref;
  int renderer_source;
  char *actual_renderer;
  gboolean renderer_restart_required;
} App;

void prototype_create(App *a, GtkWidget *overlay);
void prototype_free(App *a);
gboolean prototype_play(App *a);
void prototype_exit(App *a);
void prototype_back(App *a);
void prototype_restart(App *a);
const char *prototype_active(App *a);
guint64 prototype_revision(App *a);
gboolean prototype_can_go_back(App *a);
gboolean prototype_busy(App *a);
gboolean prototype_start_frame(App *a, const char *frame_id, gboolean *changed,
                               GError **error);
gboolean prototype_activate_control(App *a, const char *control_id,
                                    guint64 expected_preview_rev,
                                    gboolean *changed, GError **error);
gboolean prototype_back_checked(App *a, guint64 expected_preview_rev,
                                gboolean *changed, GError **error);
gboolean prototype_exit_checked(App *a, guint64 expected_preview_rev,
                                gboolean *changed, GError **error);
void prototype_resize(App *a);
gboolean prototype_draw(App *a, cairo_t *cr);
void prototype_overlay(App *a, cairo_t *cr);
void prototype_cancel_link(App *a);
void navigator_create(App *a, GtkWidget *host);
void navigator_toggle(App *a, gboolean search);
void navigator_refresh(App *a);
void navigator_free(App *a);
gboolean navigator_visible(App *a);
void navigator_focus(App *a, const char *id);
void frame_ui_create(App *a);
void frame_ui_draw(App *a, cairo_t *cr);
void frame_drag_expand(App *a);
void frame_drop(App *a, JsonArray *commands);
GHashTable *frame_selection(App *a);
void frame_assign(App *a, const char *screen);

/* Private UI navigation and bounded benchmark diagnostics. Camera fields stay
 * synchronous for bridge callers; raster_timer is a widget tick callback ID. */
void app_navigation_init(App *a);
void app_navigation_stop(App *a);
void app_navigation_changed(App *a);
void app_navigation_schedule(App *a);
void app_navigation_zoom_at(App *a, double zoom, double x, double y);
void app_navigation_finish_pan(App *a);
void app_navigation_refresh(App *a);
gboolean app_navigation_approximate(App *a);
NavigationStats app_navigation_stats(App *a);
void app_navigation_reset_stats(App *a);

GQuark ld_error_quark(void);
#define LD_ERROR (ld_error_quark())
gboolean fail(GError **error, const char *format, ...) G_GNUC_PRINTF(2, 3);
JsonNode *json_object_node(void);
JsonNode *json_array_node(void);
JsonNode *json_parse(const char *text, GError **error);
JsonNode *json_parse_metadata(const char *text, GHashTable *revisions,
                              GError **error);
char *json_string(JsonNode *node, gboolean pretty);
const char *jstr(JsonObject *o, const char *key, const char *fallback);
double jnum(JsonObject *o, const char *key, double fallback);
gboolean jbool(JsonObject *o, const char *key, gboolean fallback);
Shape *shape_new(const char *type, double x, double y, double w, double h);
gboolean shape_is_frame(const Shape *s);
gboolean shape_layout_geometry_supported(const Shape *s);
Shape *shape_screen(Doc *d, const Shape *s);
gboolean frames_validate(Doc *d, GError **error);
void frames_order(Doc *d);
Shape *frame_at(Doc *d, double x, double y);
/* An export view owns only its cloned shapes array; the source must outlive
 * it. Release view.shapes, never doc_free(&view). */
Doc doc_export_view(Doc *source, const char *id, GHashTable *selection);
Shape *shape_clone(const Shape *s);
void shape_detach_geometry(Doc *d, Shape *s);
void shape_free(Shape *s);
ShapeLayout *shape_layout_ref(ShapeLayout *l);
void shape_layout_unref(ShapeLayout *l);
gboolean shape_layout_equal(const ShapeLayout *a, const ShapeLayout *b);
ShapeLayout *shape_layout_card_new(double padding, double gap,
                                   const char *photo_id, const char *title_id,
                                   const char *price_id,
                                   const char *quantity_id,
                                   const char *badge_id, double badge_offset_x,
                                   double badge_offset_y);
ShapeLayout *shape_layout_shared_new(const char *template_id);
double shape_text_measure_height(const Shape *s, double width);
void shape_string_set(char **field, const char *value);
void shape_string_take(char **field, char *value);
JsonNode *shape_json(const Shape *s);
GBytes *shape_encoded(Shape *shape);
DocSnapshot *doc_snapshot(Doc *doc, GError **error);
void doc_snapshot_free(DocSnapshot *snapshot);
gboolean doc_write_segments(const char *path, DocSnapshot *snapshot,
                            GError **error);
Shape *shape_parse(JsonObject *o, GError **error);
Doc *doc_new(const char *name);
void doc_free(Doc *d);
Shape *doc_find(Doc *d, const char *id);
void doc_reindex(Doc *d);
GPtrArray *doc_group(Doc *d, const char *id);
char *doc_serialize(Doc *d, GError **error);
gboolean doc_write_snapshot(const char *path, const char *data, GError **error);
JsonNode *doc_json(Doc *d);
int doc_required_format(Doc *d);
gboolean doc_load(Doc *d, const char *path, GError **error);
gboolean doc_load_unlocked(Doc *d, const char *path, GError **error);
gboolean doc_load_bytes(Doc *d, const char *data, gsize len, GError **error);
gboolean doc_save(Doc *d, GError **error);
gboolean doc_lock(Doc *d, const char *path, GError **error);
gboolean doc_apply(Doc *d, JsonArray *commands, const char *actor,
                   GError **error);
gboolean doc_undo(Doc *d, gboolean redo, GError **error);
gboolean doc_validate(Doc *d, JsonArray *commands, const char *actor,
                      GError **error);
gboolean doc_stage_preview(Doc *d, JsonArray *commands, const char *actor,
                           Doc **out_staged, GPtrArray **out_changed_ids,
                           GError **error);
HtmlPage *html_page_ref(HtmlPage *p);
void html_page_unref(HtmlPage *p);
const char *html_page_source(HtmlPage *p);
HtmlPage *html_page_new(const char *id, const char *source, JsonArray *objects,
                        double x, double y, double width, double height,
                        double dpi, GError **error);
HtmlPage *html_page_pause(HtmlPage *p);
void html_page_share(HtmlPage *p, HtmlPage *previous);
HtmlPage *html_page_for_shape(Doc *d, const char *id);
guint html_page_count(Doc *d, HtmlPage *p);
gboolean html_page_equal(HtmlPage *a, HtmlPage *b);
GHashTable *html_pages_copy(GHashTable *pages);
GHashTable *html_pages_delta(GHashTable *a, GHashTable *b);
void html_pages_restore(Doc *d, GHashTable *changes);
gsize html_pages_bytes(GHashTable *pages);
gsize html_pages_shared_bytes(GHashTable *before, GHashTable *after);
JsonNode *html_page_json(HtmlPage *p, gboolean source);
JsonNode *html_pages_json(GHashTable *pages, gboolean source);
JsonNode *html_pages_summary(Doc *d);
gboolean html_pages_parse(JsonNode *node, GHashTable **out, GError **error);
gboolean doc_apply_html(Doc *d, const char *id, HtmlPage *page,
                        JsonArray *objects, const char *actor, gboolean dry_run,
                        GError **error);
gboolean doc_save_as(Doc *d, const char *path, GError **error);
gboolean doc_mark_owned_draft(const Doc *d, GError **error);
gboolean doc_is_owned_draft(const char *path, const char *expected_doc_id);
gboolean doc_remove_owned_draft(const char *path, const char *expected_doc_id,
                                const char *dest_path, GError **error);
#ifdef SIDESKETCH_TEST_IO
typedef void (*DraftCleanupTestHook)(const char *stage, const char *dir_path,
                                     const char *target_name,
                                     gpointer user_data);
void doc_cleanup_set_test_hook(DraftCleanupTestHook hook, gpointer user_data);
#endif
JsonNode *command_create(Shape *s);
JsonNode *command_update(Shape *s);
JsonArray *commands_new(void);
void commands_add(JsonArray *a, JsonNode *n);
void doc_bounds(Doc *d, double *x, double *y, double *w, double *h);
void shape_endpoints(Doc *d, Shape *s, Point *a, Point *b);
gboolean shape_hit(Doc *d, Shape *s, double x, double y, double tolerance);
void draw_shape(cairo_t *cr, Doc *doc, Shape *s);
void draw_shape_detail(cairo_t *cr, Doc *doc, Shape *s, gboolean text,
                       gboolean bars, double min_width);
void draw_document(cairo_t *cr, Doc *d);
void draw_grid(cairo_t *cr, int width, int height, double zoom, double px,
               double py);
PangoLayout *canvas_text_layout(cairo_t *cr);
PangoLayout *shape_layout(cairo_t *cr, Doc *doc, Shape *s,
                          TextMetrics *metrics);
void shape_text_autosize(Shape *s);
void shape_bounds(Doc *d, Shape *s, double *x, double *y, double *w, double *h);
JsonNode *shape_render_facts(Doc *doc, Shape *s);
JsonNode *shape_render_facts_ex(Doc *doc, Shape *s, gboolean detailed);
gboolean shape_text_ink_bounds(Doc *doc, Shape *s, double *x, double *y,
                               double *w, double *h);
void render_background(cairo_t *cr, const char *background);
void render_layout_cache_begin(void);
void render_layout_cache_end(void);
SceneCache *scene_cache_new(void);
void scene_cache_set_interactive(SceneCache *cache, gboolean enabled);
void scene_cache_set_light(SceneCache *cache, gboolean light);
void scene_cache_set_target_scale(SceneCache *cache, double scale);
void scene_cache_draw_shape(SceneCache *cache, cairo_t *cr, Doc *doc, Shape *s);
void scene_cache_free(SceneCache *cache);
void scene_cache_draw(SceneCache *cache, cairo_t *cr, Doc *doc,
                      GHashTable *hidden);
GPtrArray *scene_cache_query(SceneCache *cache, Doc *doc, double x, double y,
                             double w, double h);
void scene_cache_paint(SceneCache *cache, cairo_t *cr, Doc *doc,
                       GHashTable *hidden, double zoom, double px, double py,
                       int w, int h, gboolean approximate, gboolean grid);
gboolean scene_cache_step(SceneCache *cache, Doc *doc, gint64 deadline,
                          gboolean *changed);
gboolean scene_cache_warm(SceneCache *cache, Doc *doc);
gboolean scene_cache_pending(SceneCache *cache);
gboolean scene_cache_damage(SceneCache *cache, double zoom, double px, double py,
                            int width, int height, GdkRectangle *damage);
gsize scene_cache_bytes(SceneCache *cache);
void scene_cache_end_drag(SceneCache *cache);
gsize scene_cache_drag_bytes(SceneCache *cache);
gboolean scene_cache_drag(SceneCache *cache, cairo_t *world_cr, Doc *view,
                          GPtrArray *shapes, double zoom, double dx, double dy);
cairo_pattern_t *grid_pattern_new(double zoom, double scale, double *period);
cairo_pattern_t *grid_pattern_new_tinted(double zoom, double scale,
                                         double *period, double r, double g,
                                         double b, double a);
void grid_pattern_paint(cairo_t *cr, cairo_pattern_t *pattern, double period,
                        int w, int h, double px, double py);
void scene_cache_grid(SceneCache *cache, cairo_t *cr, int w, int h, double zoom,
                      double px, double py);
gboolean export_image(Doc *d, const char *path, const char *format, int scale,
                      gboolean background, GError **error);
gboolean export_image_options(Doc *d, const char *path, ExportOptions *options,
                              GError **error);
GBytes *export_svg_clipboard(Doc *selection, GError **error);
void export_draw_preview(cairo_t *cr, Doc *d, ExportOptions *options,
                         double width, double height);
gboolean export_png_size(const char *path, guint32 *width, guint32 *height);
char *export_text(Doc *d, int columns, gboolean unicode, const char *wrapper,
                  gboolean fenced, GError **error);
char *export_text_region(Doc *d, int columns, gboolean unicode,
                         const char *wrapper, gboolean fenced,
                         const ExportOptions *options, GError **error);
Bridge *bridge_start(App *app, GError **error);
void bridge_stop(Bridge *b);
void bridge_changed(Bridge *b, const char *event, const char *actor);
void bridge_preview(Bridge *b);
int bridge_cli(int argc, char **argv);
JsonNode *app_state(App *app);
gboolean app_apply(App *app, JsonArray *commands, const char *actor,
                   GError **error);
void app_changed(App *app, const char *actor);
void app_schedule_cleanup(App *app);
gboolean ui_inspector_has_pending(App *app);
void app_refresh(App *app);
void app_reveal_editor(App *app, gboolean fit_or_explicit);
gboolean ui_start_is_visible(App *app);
void app_fit(App *app);
gboolean app_save(App *app);
void app_set_cli_renderer(const char *name);
int app_run(int argc, char **argv, const char *path);
int app_new(int argc, char **argv, const char *name);
int app_open_existing(int argc, char **argv, const char *path);
int mcp_run(void);
JsonNode *agent_catalog(void);
gboolean agent_validate(const char *tool, JsonObject *args, GError **error);
JsonArray *agent_compile(Doc *doc, const char *tool, JsonObject *args,
                         GError **error);
JsonNode *agent_inspect(App *app, JsonObject *args, JsonNode *state,
                        const char *preview_path, GError **error);
JsonNode *bridge_discover(GError **error);
JsonNode *bridge_call(const char *session, JsonNode *request, GError **error);
JsonNode *agent_remote(const char *tool, JsonObject *args, GError **error);

gboolean agent_scope(App *app, JsonObject *args, ExportOptions *options,
                     GError **error);
gboolean agent_scope_doc(App *app, Doc *doc, JsonObject *args,
                         ExportOptions *options, GError **error);
gboolean agent_in_scope_doc(App *app, Doc *doc, Shape *s, JsonObject *scope,
                            ExportOptions *opts);
void bridge_client_cancel(GCancellable *cancel);

/* Normal desktop recovery only; strict connector opening never calls this. */
Doc *doc_recover(const char *path, gboolean *saved, GError **error);
gboolean doc_has_backup(const char *path);
gboolean doc_is_newer_version(const char *path, int *out_version);
