#include "ui_internal.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define HOME_RECENT_PERSIST 20
#define HOME_REMOVED_PERSIST 100
#define HOME_MAX_ROWS 50
#define HOME_DISCOVERY_BUDGET 32

typedef struct {
  char *path;
  char *identity;
  char *title;
  char *subtitle;
  gint64 mtime;
  gboolean missing;
  gboolean is_current;
} RecentEntry;

typedef struct {
  guint generation;
  GQueue dirs;
  GDir *cur_dir;
  char *cur_dir_path;
  GQueue files;
  GHashTable *seen_dirs;
  GHashTable *seen_files;
  GPtrArray *candidates;
} DiscoveryJob;

struct UiStart {
  App *app;
  UiHooks hooks;
  gboolean show_start_screen;
  GPtrArray *recent_paths;
  GPtrArray *removed_paths;

  gboolean visible;
  gboolean needs_initial_fit;
  gboolean has_camera;
  double cam_zoom, cam_pan_x, cam_pan_y;
  int cam_w, cam_h;

  DiscoveryJob *job;
  guint discovery_idle;
  guint job_generation;

  GPtrArray *entries;
  gboolean building;

  GtkWidget *page;
  GtkWidget *search_entry;
  GtkWidget *new_btn;
  GtkWidget *open_btn;
  GtkWidget *list_box;
  GtkWidget *empty_lbl;
  GtkWidget *count_lbl;
  GtkWidget *templates_btn;
  GtkWidget *templates_pop;
  GtkWidget *recover_btn;
};

static void recent_entry_free(RecentEntry *e) {
  if (!e)
    return;
  g_free(e->path);
  g_free(e->identity);
  g_free(e->title);
  g_free(e->subtitle);
  g_free(e);
}

static char *resolve_identity(const char *path) {
  if (!path || !*path)
    return g_strdup("");
  char *real = realpath(path, NULL);
  if (real) {
    char *copy = g_strdup(real);
    free(real);
    return copy;
  }
  return g_canonicalize_filename(path, NULL);
}

char *ui_drawing_title_from_header(const char *path, const char *fallback) {
  const char *fb = fallback ? fallback : "Untitled";
  if (!path || !*path)
    return g_strdup(fb);
  char header[4097];
  FILE *file = fopen(path, "r");
  if (!file)
    return g_strdup(fb);
  size_t len = fread(header, 1, sizeof(header) - 1, file);
  fclose(file);
  header[len] = 0;
  char *key = strstr(header, "\"name\""),
       *start = key ? strchr(key, ':') : NULL;
  if (!start)
    return g_strdup(fb);
  start++;
  while (g_ascii_isspace(*start))
    start++;
  if (*start != '"')
    return g_strdup(fb);
  gboolean escaped = FALSE;
  for (char *end = start + 1; *end; end++) {
    if (!escaped && *end == '"') {
      char *token = g_strndup(start, end - start + 1);
      JsonNode *value = json_parse(token, NULL);
      g_free(token);
      const char *parsed =
          value && JSON_NODE_HOLDS_VALUE(value) &&
                  json_node_get_value_type(value) == G_TYPE_STRING
              ? json_node_get_string(value)
              : NULL;
      char *title = parsed && *parsed ? g_strdup(parsed) : g_strdup(fb);
      if (value)
        json_node_free(value);
      return title;
    }
    escaped = !escaped && *end == '\\';
  }
  return g_strdup(fb);
}

static void discovery_job_free(DiscoveryJob *j) {
  if (!j)
    return;
  if (j->cur_dir)
    g_dir_close(j->cur_dir);
  g_free(j->cur_dir_path);
  g_queue_clear_full(&j->dirs, g_free);
  g_queue_clear_full(&j->files, g_free);
  if (j->seen_dirs)
    g_hash_table_unref(j->seen_dirs);
  if (j->seen_files)
    g_hash_table_unref(j->seen_files);
  if (j->candidates)
    g_ptr_array_unref(j->candidates);
  g_free(j);
}

static void cancel_discovery(UiStart *st) {
  if (!st)
    return;
  st->job_generation++;
  if (st->discovery_idle) {
    g_source_remove(st->discovery_idle);
    st->discovery_idle = 0;
  }
  if (st->job) {
    discovery_job_free(st->job);
    st->job = NULL;
  }
}

void ui_start_init(App *a, gboolean show_start_screen) {
  if (!a || a->start)
    return;
  UiStart *st = g_new0(UiStart, 1);
  st->app = a;
  st->show_start_screen = show_start_screen;
  st->recent_paths = g_ptr_array_new_with_free_func(g_free);
  st->removed_paths = g_ptr_array_new_with_free_func(g_free);
  st->entries =
      g_ptr_array_new_with_free_func((GDestroyNotify)recent_entry_free);
  a->start = st;
}

void ui_start_free(App *a) {
  if (!a || !a->start)
    return;
  UiStart *st = a->start;
  cancel_discovery(st);
  if (st->recent_paths)
    g_ptr_array_unref(st->recent_paths);
  if (st->removed_paths)
    g_ptr_array_unref(st->removed_paths);
  if (st->entries)
    g_ptr_array_unref(st->entries);
  g_free(st);
  a->start = NULL;
}

gboolean ui_start_pref(App *a) {
  return a && a->start ? a->start->show_start_screen : TRUE;
}

void ui_start_set_pref(App *a, gboolean show_start_screen) {
  if (a && a->start)
    a->start->show_start_screen = show_start_screen;
}

void ui_start_set_recent_paths(App *a, GPtrArray *paths) {
  if (!a || !a->start)
    return;
  g_ptr_array_set_size(a->start->recent_paths, 0);
  if (!paths)
    return;
  GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  for (guint i = 0; i < paths->len &&
                    a->start->recent_paths->len < HOME_RECENT_PERSIST;
       i++) {
    const char *p = g_ptr_array_index(paths, i);
    if (!p || !*p)
      continue;
    char *id = resolve_identity(p);
    if (!g_hash_table_contains(seen, id)) {
      g_hash_table_add(seen, g_strdup(id));
      g_ptr_array_add(a->start->recent_paths, g_strdup(p));
    }
    g_free(id);
  }
  g_hash_table_unref(seen);
}

const GPtrArray *ui_start_recent_paths(App *a) {
  return a && a->start ? a->start->recent_paths : NULL;
}

static gboolean is_removed_identity(UiStart *st, const char *id,
                                    const char *path) {
  if (!st || !st->removed_paths)
    return FALSE;
  for (guint i = 0; i < st->removed_paths->len; i++) {
    const char *rp = g_ptr_array_index(st->removed_paths, i);
    if ((id && !strcmp(rp, id)) || (path && !strcmp(rp, path)))
      return TRUE;
    char *rid = resolve_identity(rp);
    gboolean match = (id && !strcmp(rid, id)) || (path && !strcmp(rid, path));
    g_free(rid);
    if (match)
      return TRUE;
  }
  return FALSE;
}

void ui_start_set_removed_paths(App *a, GPtrArray *paths) {
  if (!a || !a->start || !a->start->removed_paths)
    return;
  g_ptr_array_set_size(a->start->removed_paths, 0);
  if (!paths)
    return;
  GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  for (guint i = 0; i < paths->len &&
                    a->start->removed_paths->len < HOME_REMOVED_PERSIST;
       i++) {
    const char *p = g_ptr_array_index(paths, i);
    if (!p || !*p)
      continue;
    char *id = resolve_identity(p);
    if (!g_hash_table_contains(seen, id)) {
      g_hash_table_add(seen, g_strdup(id));
      g_ptr_array_add(a->start->removed_paths, g_strdup(id));
    }
    g_free(id);
  }
  g_hash_table_unref(seen);
}

const GPtrArray *ui_start_removed_paths(App *a) {
  return a && a->start ? a->start->removed_paths : NULL;
}

void ui_start_unremove_recent(App *a, const char *path) {
  if (!a || !a->start || !a->start->removed_paths || !path || !*path)
    return;
  UiStart *st = a->start;
  char *id = resolve_identity(path);
  for (guint i = st->removed_paths->len; i > 0; i--) {
    const char *cur = g_ptr_array_index(st->removed_paths, i - 1);
    char *cur_id = resolve_identity(cur);
    gboolean match = !strcmp(cur_id, id) || !strcmp(cur, id) || !strcmp(cur, path);
    g_free(cur_id);
    if (match)
      g_ptr_array_remove_index(st->removed_paths, i - 1);
  }
  g_free(id);
}

void ui_start_record_recent(App *a, const char *path) {
  if (!a || !a->start || !path || !*path)
    return;
  UiStart *st = a->start;
  char *id = resolve_identity(path);
  if (is_removed_identity(st, id, path)) {
    g_free(id);
    return;
  }
  for (guint i = st->recent_paths->len; i > 0; i--) {
    const char *cur = g_ptr_array_index(st->recent_paths, i - 1);
    char *cur_id = resolve_identity(cur);
    gboolean match = !strcmp(cur_id, id) || !strcmp(cur, path);
    g_free(cur_id);
    if (match)
      g_ptr_array_remove_index(st->recent_paths, i - 1);
  }
  g_free(id);
  g_ptr_array_insert(st->recent_paths, 0, g_strdup(path));
  while (st->recent_paths->len > HOME_RECENT_PERSIST)
    g_ptr_array_remove_index(st->recent_paths, st->recent_paths->len - 1);
}

static void rebuild_rows(App *a);

void ui_start_remove_recent(App *a, const char *path) {
  if (!a || !a->start || !path || !*path)
    return;
  UiStart *st = a->start;
  char *id = resolve_identity(path);
  gboolean changed = FALSE;
  for (guint i = st->recent_paths->len; i > 0; i--) {
    const char *cur = g_ptr_array_index(st->recent_paths, i - 1);
    char *cur_id = resolve_identity(cur);
    if (!strcmp(cur_id, id) || !strcmp(cur, path)) {
      g_ptr_array_remove_index(st->recent_paths, i - 1);
      changed = TRUE;
    }
    g_free(cur_id);
  }
  for (guint i = st->entries->len; i > 0; i--) {
    RecentEntry *e = g_ptr_array_index(st->entries, i - 1);
    if (!strcmp(e->identity, id) || !strcmp(e->path, path)) {
      g_ptr_array_remove_index(st->entries, i - 1);
      changed = TRUE;
    }
  }
  if (st->removed_paths) {
    gboolean already_head =
        st->removed_paths->len > 0 &&
        !strcmp(g_ptr_array_index(st->removed_paths, 0), id);
    if (!already_head) {
      for (guint i = st->removed_paths->len; i > 0; i--) {
        if (!strcmp(g_ptr_array_index(st->removed_paths, i - 1), id))
          g_ptr_array_remove_index(st->removed_paths, i - 1);
      }
      g_ptr_array_insert(st->removed_paths, 0, g_strdup(id));
      while (st->removed_paths->len > HOME_REMOVED_PERSIST)
        g_ptr_array_remove_index(st->removed_paths,
                                 st->removed_paths->len - 1);
      changed = TRUE;
    }
  }
  g_free(id);
  if (changed && st->hooks.save_settings)
    st->hooks.save_settings(a);
  if (st->visible)
    rebuild_rows(a);
}

static char *format_modified_date(gint64 mtime, gboolean missing) {
  if (missing || mtime <= 0)
    return g_strdup(missing ? "Missing" : "");
  GDateTime *dt = g_date_time_new_from_unix_local(mtime);
  GDateTime *now = g_date_time_new_now_local();
  if (!dt || !now) {
    if (dt)
      g_date_time_unref(dt);
    if (now)
      g_date_time_unref(now);
    return g_strdup("");
  }
  char *res = NULL;
  if (g_date_time_get_year(dt) == g_date_time_get_year(now) &&
      g_date_time_get_day_of_year(dt) == g_date_time_get_day_of_year(now))
    res = g_strdup("Today");
  else {
    GDateTime *yest = g_date_time_add_days(now, -1);
    if (yest && g_date_time_get_year(dt) == g_date_time_get_year(yest) &&
        g_date_time_get_day_of_year(dt) ==
            g_date_time_get_day_of_year(yest))
      res = g_strdup("Yesterday");
    else if (g_date_time_get_year(dt) == g_date_time_get_year(now))
      res = g_date_time_format(dt, "%e %b");
    else
      res = g_date_time_format(dt, "%e %b %Y");
    if (yest)
      g_date_time_unref(yest);
  }
  g_date_time_unref(dt);
  g_date_time_unref(now);
  if (!res)
    return g_strdup("");
  g_strchug(res);
  return res;
}

static char *format_subtitle(App *a, const char *path, gboolean missing,
                             gboolean is_current) {
  char *base = g_path_get_basename(path);
  char *dir = g_path_get_dirname(path);
  char *parent = g_path_get_basename(dir);
  char *internal_dir =
      g_build_filename(g_get_user_data_dir(), LD_STORAGE_ID, "drawings", NULL);
  const char *docs = g_get_user_special_dir(G_USER_DIRECTORY_DOCUMENTS);
  char *docs_ss =
      docs && *docs ? g_build_filename(docs, "SideSketch", NULL) : NULL;

  const char *loc = parent && *parent ? parent : dir;
  if (!strcmp(dir, internal_dir))
    loc = "App drawings";
  else if (docs_ss && !strcmp(dir, docs_ss))
    loc = "Documents/SideSketch";

  char *out;
  if (missing)
    out = g_strdup_printf("Missing or unavailable · %s", path);
  else if (is_current)
    out = g_strdup_printf("Open in session · %s · %s", loc, base);
  else
    out = g_strdup_printf("%s · %s", loc, base);

  g_free(docs_ss);
  g_free(internal_dir);
  g_free(parent);
  g_free(dir);
  g_free(base);
  return out;
}

static gboolean entry_matches_query(const RecentEntry *e, const char *q) {
  if (!q || !*q)
    return TRUE;
  char *nq = g_utf8_casefold(q, -1);
  char *nt = e->title ? g_utf8_casefold(e->title, -1) : g_strdup("");
  char *np = e->path ? g_utf8_casefold(e->path, -1) : g_strdup("");
  gboolean hit = strstr(nt, nq) != NULL || strstr(np, nq) != NULL;
  g_free(np);
  g_free(nt);
  g_free(nq);
  return hit;
}

static void on_row_remove_clicked(GtkButton *b, gpointer data) {
  App *a = data;
  const char *path = g_object_get_data(G_OBJECT(b), "recent-path");
  if (path)
    ui_start_remove_recent(a, path);
}

static void activate_entry_path(App *a, const char *path, gboolean missing) {
  if (!a || !a->start || !path || !*path)
    return;
  UiStart *st = a->start;
  if (missing || !g_file_test(path, G_FILE_TEST_EXISTS)) {
    GtkWidget *d = gtk_message_dialog_new(
        GTK_WINDOW(a->window), GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING,
        GTK_BUTTONS_NONE,
        "This drawing file is missing or unavailable:\n%s\n\nRemove it from "
        "your recent drawings list?",
        path);
    gtk_dialog_add_buttons(GTK_DIALOG(d), "Keep", GTK_RESPONSE_CANCEL,
                           "Remove from list", GTK_RESPONSE_ACCEPT, NULL);
    int resp = gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
    if (resp == GTK_RESPONSE_ACCEPT)
      ui_start_remove_recent(a, path);
    return;
  }
  if (a->doc && a->doc->path) {
    char *cur_id = resolve_identity(a->doc->path);
    char *target_id = resolve_identity(path);
    gboolean same = !strcmp(cur_id, target_id);
    g_free(cur_id);
    g_free(target_id);
    if (same) {
      ui_start_show_editor(a, FALSE);
      return;
    }
  }
  if (st->hooks.open_path) {
    Doc *before = a->doc;
    st->hooks.open_path(a, path);
    if (a->doc != before && !a->save_failed) {
      ui_start_record_recent(a, a->doc->path ? a->doc->path : path);
      if (st->hooks.save_settings)
        st->hooks.save_settings(a);
    }
    if (a->doc != before)
      ui_start_show_editor(a, TRUE);
  }
}

static void on_list_row_activated(GtkListBox *box, GtkListBoxRow *row,
                                  gpointer data) {
  (void)box;
  App *a = data;
  if (!row)
    return;
  const char *path = g_object_get_data(G_OBJECT(row), "recent-path");
  gboolean missing =
      GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "recent-missing"));
  activate_entry_path(a, path, missing);
}

static void rebuild_rows(App *a) {
  if (!a || !a->start || !a->start->list_box)
    return;
  UiStart *st = a->start;
  GList *children = gtk_container_get_children(GTK_CONTAINER(st->list_box));
  for (GList *l = children; l; l = l->next)
    gtk_widget_destroy(GTK_WIDGET(l->data));
  g_list_free(children);

  const char *q =
      st->search_entry ? gtk_entry_get_text(GTK_ENTRY(st->search_entry)) : "";
  guint shown = 0;
  for (guint i = 0; i < st->entries->len; i++) {
    RecentEntry *e = g_ptr_array_index(st->entries, i);
    if (!entry_matches_query(e, q))
      continue;
    GtkWidget *row = gtk_list_box_row_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(row),
                                "quiet-start-row");
    g_object_set_data_full(G_OBJECT(row), "recent-path", g_strdup(e->path),
                           g_free);
    g_object_set_data(G_OBJECT(row), "recent-missing",
                      GINT_TO_POINTER(e->missing));

    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *icon = gtk_label_new(e->missing ? "!" : "📄");
    gtk_style_context_add_class(gtk_widget_get_style_context(icon), "muted");
    gtk_box_pack_start(GTK_BOX(hbox), icon, FALSE, FALSE, 0);

    GtkWidget *meta = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    GtkWidget *title = gtk_label_new(e->title);
    gtk_label_set_xalign(GTK_LABEL(title), 0.0);
    gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(title),
                                "quiet-start-row-title");
    if (e->missing)
      gtk_style_context_add_class(gtk_widget_get_style_context(title),
                                  "missing");
    GtkWidget *sub = gtk_label_new(e->subtitle);
    gtk_label_set_xalign(GTK_LABEL(sub), 0.0);
    gtk_label_set_ellipsize(GTK_LABEL(sub), PANGO_ELLIPSIZE_MIDDLE);
    gtk_style_context_add_class(gtk_widget_get_style_context(sub), "muted");
    gtk_box_pack_start(GTK_BOX(meta), title, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(meta), sub, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(hbox), meta, TRUE, TRUE, 0);

    char *date_str = format_modified_date(e->mtime, e->missing);
    GtkWidget *date = gtk_label_new(date_str);
    g_free(date_str);
    gtk_style_context_add_class(gtk_widget_get_style_context(date), "muted");
    gtk_box_pack_start(GTK_BOX(hbox), date, FALSE, FALSE, 4);

    GtkWidget *rm = gtk_button_new_with_label("×");
    gtk_style_context_add_class(gtk_widget_get_style_context(rm),
                                "quiet-start-remove");
    gtk_widget_set_tooltip_text(rm, "Remove from recent list");
    char *acc = g_strdup_printf("Remove %s from recents", e->title);
    atk_object_set_name(gtk_widget_get_accessible(rm), acc);
    g_free(acc);
    g_object_set_data_full(G_OBJECT(rm), "recent-path", g_strdup(e->path),
                           g_free);
    g_signal_connect(rm, "clicked", G_CALLBACK(on_row_remove_clicked), a);
    gtk_box_pack_start(GTK_BOX(hbox), rm, FALSE, FALSE, 0);

    GtkWidget *chev = gtk_label_new("›");
    gtk_style_context_add_class(gtk_widget_get_style_context(chev), "muted");
    gtk_box_pack_start(GTK_BOX(hbox), chev, FALSE, FALSE, 2);

    gtk_container_add(GTK_CONTAINER(row), hbox);
    gtk_container_add(GTK_CONTAINER(st->list_box), row);
    shown++;
  }
  gtk_widget_show_all(st->list_box);

  if (st->empty_lbl) {
    if (shown == 0) {
      gtk_label_set_text(
          GTK_LABEL(st->empty_lbl),
          (q && *q) ? "No matching drawings."
                    : "No recent drawings yet. Create or open a drawing to get "
                      "started.");
      gtk_widget_show(st->empty_lbl);
    } else {
      gtk_widget_hide(st->empty_lbl);
    }
  }
  if (st->count_lbl) {
    char *msg = g_strdup_printf("%u drawing%s", shown, shown == 1 ? "" : "s");
    gtk_label_set_text(GTK_LABEL(st->count_lbl), msg);
    g_free(msg);
  }
}

static int compare_entries(gconstpointer ap, gconstpointer bp) {
  const RecentEntry *a = *(const RecentEntry *const *)ap;
  const RecentEntry *b = *(const RecentEntry *const *)bp;
  if (a->missing != b->missing)
    return a->missing ? 1 : -1;
  if (a->mtime != b->mtime)
    return (b->mtime > a->mtime) ? 1 : -1;
  if (a->is_current != b->is_current)
    return a->is_current ? -1 : 1;
  return g_strcmp0(a->title, b->title);
}

static void insert_bounded_candidate(DiscoveryJob *j, RecentEntry *e) {
  guint pos = j->candidates->len;
  for (guint i = 0; i < j->candidates->len; i++) {
    RecentEntry *cur = g_ptr_array_index(j->candidates, i);
    if (compare_entries(&e, &cur) < 0) {
      pos = i;
      break;
    }
  }
  if (pos >= HOME_MAX_ROWS) {
    recent_entry_free(e);
    return;
  }
  g_ptr_array_insert(j->candidates, pos, e);
  while (j->candidates->len > HOME_MAX_ROWS)
    g_ptr_array_remove_index(j->candidates, j->candidates->len - 1);
}

static void inspect_candidate_file(App *a, DiscoveryJob *j, const char *path) {
  if (!path || !*path)
    return;
  char *id = resolve_identity(path);
  if (is_removed_identity(a->start, id, path) ||
      g_hash_table_contains(j->seen_files, id)) {
    g_free(id);
    return;
  }
  for (guint i = 0; i < j->candidates->len; i++) {
    RecentEntry *existing = g_ptr_array_index(j->candidates, i);
    if (!strcmp(existing->identity, id)) {
      g_free(id);
      return;
    }
  }

  struct stat stbuf;
  gboolean accessible = (stat(path, &stbuf) == 0 && S_ISREG(stbuf.st_mode) &&
                         access(path, R_OK) == 0);
  gboolean from_recent_list = FALSE;
  if (a->start && a->start->recent_paths) {
    for (guint i = 0; i < a->start->recent_paths->len; i++) {
      const char *rp = g_ptr_array_index(a->start->recent_paths, i);
      char *rid = resolve_identity(rp);
      if (!strcmp(rid, id) || !strcmp(rp, path))
        from_recent_list = TRUE;
      g_free(rid);
      if (from_recent_list)
        break;
    }
  }
  if (!accessible && !from_recent_list) {
    g_free(id);
    return;
  }

  gboolean is_current = FALSE;
  if (a->doc && a->doc->path) {
    char *doc_id = resolve_identity(a->doc->path);
    is_current = !strcmp(doc_id, id);
    g_free(doc_id);
  }
  if (from_recent_list || is_current)
    g_hash_table_add(j->seen_files, g_strdup(id));

  gboolean missing = !accessible;
  gint64 mtime = accessible ? (gint64)stbuf.st_mtime : 0;
  if (j->candidates->len >= HOME_MAX_ROWS) {
    const RecentEntry *worst =
        g_ptr_array_index(j->candidates, HOME_MAX_ROWS - 1);
    if (missing != worst->missing
            ? missing
            : (mtime != worst->mtime ? mtime < worst->mtime
                                     : (!is_current && worst->is_current))) {
      g_free(id);
      return;
    }
  }

  char *base = g_path_get_basename(path);
  char *title =
      (is_current && a->doc && a->doc->name && *a->doc->name)
          ? g_strdup(a->doc->name)
          : (accessible ? ui_drawing_title_from_header(path, base)
                        : g_strdup(base));
  g_free(base);

  RecentEntry *e = g_new0(RecentEntry, 1);
  e->path = g_strdup(path);
  e->identity = id;
  e->title = title;
  e->missing = missing;
  e->is_current = is_current;
  e->mtime = mtime;
  e->subtitle = format_subtitle(a, path, e->missing, e->is_current);
  insert_bounded_candidate(j, e);
}

static void enqueue_dir_if_new(DiscoveryJob *j, const char *dir) {
  if (!dir || !*dir || !g_file_test(dir, G_FILE_TEST_IS_DIR))
    return;
  char *did = resolve_identity(dir);
  if (!g_hash_table_contains(j->seen_dirs, did)) {
    g_hash_table_add(j->seen_dirs, did);
    g_queue_push_tail(&j->dirs, g_strdup(dir));
  } else {
    g_free(did);
  }
}

static gboolean discovery_idle_cb(gpointer data) {
  App *a = data;
  if (!a || !a->start || !a->start->job)
    return G_SOURCE_REMOVE;
  UiStart *st = a->start;
  DiscoveryJob *j = st->job;
  if (j->generation != st->job_generation || !st->visible) {
    cancel_discovery(st);
    return G_SOURCE_REMOVE;
  }

  int budget = HOME_DISCOVERY_BUDGET;
  while (budget > 0) {
    if (!g_queue_is_empty(&j->files)) {
      char *fpath = g_queue_pop_head(&j->files);
      inspect_candidate_file(a, j, fpath);
      g_free(fpath);
      budget--;
      continue;
    }
    if (!j->cur_dir && !g_queue_is_empty(&j->dirs)) {
      g_free(j->cur_dir_path);
      j->cur_dir_path = g_queue_pop_head(&j->dirs);
      j->cur_dir = g_dir_open(j->cur_dir_path, 0, NULL);
    }
    if (j->cur_dir) {
      const char *name = g_dir_read_name(j->cur_dir);
      if (!name) {
        g_dir_close(j->cur_dir);
        j->cur_dir = NULL;
        g_clear_pointer(&j->cur_dir_path, g_free);
        continue;
      }
      budget--;
      if (g_str_has_suffix(name, ".ldv.json"))
        g_queue_push_tail(&j->files,
                          g_build_filename(j->cur_dir_path, name, NULL));
      continue;
    }
    break;
  }

  if (j->cur_dir || !g_queue_is_empty(&j->dirs) ||
      !g_queue_is_empty(&j->files))
    return G_SOURCE_CONTINUE;

  g_ptr_array_set_size(st->entries, 0);
  for (guint i = 0; i < j->candidates->len && i < HOME_MAX_ROWS; i++) {
    RecentEntry *e = g_ptr_array_index(j->candidates, i);
    g_ptr_array_index(j->candidates, i) = NULL;
    if (e)
      g_ptr_array_add(st->entries, e);
  }
  discovery_job_free(j);
  st->job = NULL;
  st->discovery_idle = 0;
  rebuild_rows(a);
  return G_SOURCE_REMOVE;
}

static void start_discovery(App *a) {
  if (!a || !a->start)
    return;
  UiStart *st = a->start;
  cancel_discovery(st);

  DiscoveryJob *j = g_new0(DiscoveryJob, 1);
  j->generation = ++st->job_generation;
  g_queue_init(&j->dirs);
  g_queue_init(&j->files);
  j->seen_dirs = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  j->seen_files = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  j->candidates =
      g_ptr_array_new_with_free_func((GDestroyNotify)recent_entry_free);

  if (a->doc && a->doc->path && *a->doc->path) {
    char *did = resolve_identity(a->doc->path);
    if (!is_removed_identity(st, did, a->doc->path))
      g_queue_push_tail(&j->files, g_strdup(a->doc->path));
    g_free(did);
  }
  if (st->recent_paths) {
    for (guint i = 0; i < st->recent_paths->len; i++) {
      const char *rp = g_ptr_array_index(st->recent_paths, i);
      char *rid = resolve_identity(rp);
      if (!is_removed_identity(st, rid, rp))
        g_queue_push_tail(&j->files, g_strdup(rp));
      g_free(rid);
    }
  }

  char *internal_dir =
      g_build_filename(g_get_user_data_dir(), LD_STORAGE_ID, "drawings", NULL);
  enqueue_dir_if_new(j, internal_dir);
  g_free(internal_dir);

  const char *docs = g_get_user_special_dir(G_USER_DIRECTORY_DOCUMENTS);
  if (docs && *docs) {
    char *docs_ss = g_build_filename(docs, "SideSketch", NULL);
    enqueue_dir_if_new(j, docs_ss);
    g_free(docs_ss);
  }

  st->job = j;
  st->discovery_idle = g_idle_add(discovery_idle_cb, a);
}

static void on_new_clicked(GtkButton *b, gpointer data) {
  (void)b;
  App *a = data;
  if (!a || !a->start)
    return;
  if (a->start->hooks.switch_new_drawing &&
      a->start->hooks.switch_new_drawing(a, NULL, 0, 0))
    ui_start_show_editor(a, TRUE);
}

static void on_open_clicked(GtkButton *b, gpointer data) {
  (void)b;
  App *a = data;
  if (!a || !a->start)
    return;
  Doc *before = a->doc;
  if (a->start->hooks.trigger_action)
    a->start->hooks.trigger_action(a, "open");
  if (a->doc != before) {
    if (a->doc && a->doc->path && !a->save_failed) {
      ui_start_unremove_recent(a, a->doc->path);
      ui_start_record_recent(a, a->doc->path);
      if (a->start->hooks.save_settings)
        a->start->hooks.save_settings(a);
    }
    ui_start_show_editor(a, TRUE);
  }
}

static void on_template_choice(GtkButton *b, gpointer data) {
  App *a = data;
  if (!a || !a->start)
    return;
  if (a->start->templates_pop)
    gtk_popover_popdown(GTK_POPOVER(a->start->templates_pop));
  const char *label = g_object_get_data(G_OBJECT(b), "tpl-label");
  double w = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "tpl-w"));
  double h = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "tpl-h"));
  if (a->start->hooks.switch_new_drawing &&
      a->start->hooks.switch_new_drawing(a, label, w, h))
    ui_start_show_editor(a, TRUE);
}

static void on_recover_clicked(GtkButton *b, gpointer data) {
  (void)b;
  App *a = data;
  if (!a || !a->start)
    return;
  GtkWidget *info = gtk_message_dialog_new(
      GTK_WINDOW(a->window), GTK_DIALOG_MODAL, GTK_MESSAGE_INFO,
      GTK_BUTTONS_NONE,
      "Select the original .ldv.json drawing file that failed to load.\n"
      "SideSketch will check its validated .bak backup and ask before "
      "restoring.");
  gtk_dialog_add_buttons(GTK_DIALOG(info), "Cancel", GTK_RESPONSE_CANCEL,
                         "Choose drawing…", GTK_RESPONSE_ACCEPT, NULL);
  int resp = gtk_dialog_run(GTK_DIALOG(info));
  gtk_widget_destroy(info);
  if (resp != GTK_RESPONSE_ACCEPT)
    return;

  GtkWidget *chooser = gtk_file_chooser_dialog_new(
      "Choose drawing to recover", GTK_WINDOW(a->window),
      GTK_FILE_CHOOSER_ACTION_OPEN, "Cancel", GTK_RESPONSE_CANCEL, "Check",
      GTK_RESPONSE_ACCEPT, NULL);
  GtkFileFilter *filter = gtk_file_filter_new();
  gtk_file_filter_set_name(filter, "SideSketch drawings (*.ldv.json)");
  gtk_file_filter_add_pattern(filter, "*.ldv.json");
  gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(chooser), filter);
  const char *docs = g_get_user_special_dir(G_USER_DIRECTORY_DOCUMENTS);
  if (docs && *docs) {
    char *docs_ss = g_build_filename(docs, "SideSketch", NULL);
    if (g_file_test(docs_ss, G_FILE_TEST_IS_DIR))
      gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(chooser), docs_ss);
    g_free(docs_ss);
  }
  char *chosen = gtk_dialog_run(GTK_DIALOG(chooser)) == GTK_RESPONSE_ACCEPT
                     ? gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(chooser))
                     : NULL;
  gtk_widget_destroy(chooser);
  if (!chosen)
    return;

  Doc *before = a->doc;
  if (a->start->hooks.open_path)
    a->start->hooks.open_path(a, chosen);
  g_free(chosen);
  if (a->doc != before) {
    if (a->doc && a->doc->path && !a->save_failed) {
      ui_start_unremove_recent(a, a->doc->path);
      ui_start_record_recent(a, a->doc->path);
      if (a->start->hooks.save_settings)
        a->start->hooks.save_settings(a);
    }
    ui_start_show_editor(a, TRUE);
  }
}

static void on_search_changed(GtkEditable *editable, gpointer data) {
  (void)editable;
  App *a = data;
  if (a && a->start && a->start->visible)
    rebuild_rows(a);
}

static gboolean on_search_key_press(GtkWidget *w, GdkEventKey *e,
                                    gpointer data) {
  (void)data;
  if (e->keyval == GDK_KEY_Escape) {
    if (*gtk_entry_get_text(GTK_ENTRY(w))) {
      gtk_entry_set_text(GTK_ENTRY(w), "");
      return TRUE;
    }
  }
  return FALSE;
}

static void on_scroll_allocate(GtkWidget *w, GdkRectangle *alloc,
                               gpointer data) {
  (void)w;
  GtkWidget *outer = GTK_WIDGET(data);
  if (!alloc || !outer)
    return;
  int pad = alloc->width > 768 ? (alloc->width - 720) / 2 : 24;
  if (gtk_widget_get_margin_start(outer) != pad) {
    gtk_widget_set_margin_start(outer, pad);
    gtk_widget_set_margin_end(outer, pad);
  }
}

GtkWidget *ui_start_build(App *a, const UiHooks *hooks) {
  if (!a || !a->start)
    return gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  UiStart *st = a->start;
  if (hooks)
    st->hooks = *hooks;

  GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
  gtk_widget_set_name(scroll, "start-screen");
  gtk_style_context_add_class(gtk_widget_get_style_context(scroll),
                              "quiet-start-page");
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER,
                                 GTK_POLICY_AUTOMATIC);

  GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_halign(outer, GTK_ALIGN_FILL);
  gtk_widget_set_size_request(outer, 480, -1);
  gtk_widget_set_margin_start(outer, 24);
  gtk_widget_set_margin_end(outer, 24);
  gtk_widget_set_margin_top(outer, 40);
  gtk_widget_set_margin_bottom(outer, 32);
  g_signal_connect(scroll, "size-allocate", G_CALLBACK(on_scroll_allocate),
                   outer);

  GtkWidget *header_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  GtkWidget *title = gtk_label_new("Your drawings");
  gtk_label_set_xalign(GTK_LABEL(title), 0.0);
  gtk_style_context_add_class(gtk_widget_get_style_context(title),
                              "quiet-start-title");
  GtkWidget *stored = gtk_label_new("Stored on this computer");
  gtk_widget_set_valign(stored, GTK_ALIGN_END);
  gtk_style_context_add_class(gtk_widget_get_style_context(stored), "muted");
  gtk_box_pack_start(GTK_BOX(header_row), title, TRUE, TRUE, 0);
  gtk_box_pack_end(GTK_BOX(header_row), stored, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(outer), header_row, FALSE, FALSE, 0);

  GtkWidget *action_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
  gtk_widget_set_margin_top(action_row, 20);
  gtk_widget_set_margin_bottom(action_row, 26);

  GtkWidget *new_btn = gtk_button_new_with_label("+ New drawing");
  gtk_widget_set_name(new_btn, "start-new-btn");
  atk_object_set_name(gtk_widget_get_accessible(new_btn), "New drawing");
  gtk_style_context_add_class(gtk_widget_get_style_context(new_btn),
                              "quiet-start-primary");
  g_signal_connect(new_btn, "clicked", G_CALLBACK(on_new_clicked), a);
  gtk_box_pack_start(GTK_BOX(action_row), new_btn, FALSE, FALSE, 0);

  GtkWidget *open_btn = gtk_button_new_with_label("Open file…");
  gtk_widget_set_name(open_btn, "start-open-btn");
  atk_object_set_name(gtk_widget_get_accessible(open_btn), "Open file");
  gtk_style_context_add_class(gtk_widget_get_style_context(open_btn),
                              "quiet-start-secondary");
  g_signal_connect(open_btn, "clicked", G_CALLBACK(on_open_clicked), a);
  gtk_box_pack_start(GTK_BOX(action_row), open_btn, FALSE, FALSE, 0);

  GtkWidget *search = gtk_search_entry_new();
  gtk_widget_set_name(search, "start-search-entry");
  gtk_entry_set_placeholder_text(GTK_ENTRY(search), "Search drawings");
  atk_object_set_name(gtk_widget_get_accessible(search), "Search drawings");
  gtk_widget_set_size_request(search, 180, -1);
  g_signal_connect(search, "changed", G_CALLBACK(on_search_changed), a);
  g_signal_connect(search, "key-press-event", G_CALLBACK(on_search_key_press),
                   a);
  gtk_box_pack_end(GTK_BOX(action_row), search, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(outer), action_row, FALSE, FALSE, 0);

  GtkWidget *sec_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  gtk_widget_set_margin_bottom(sec_row, 8);
  GtkWidget *rec_lbl = gtk_label_new("Recent");
  gtk_style_context_add_class(gtk_widget_get_style_context(rec_lbl), "heading");
  GtkWidget *mod_lbl = gtk_label_new("Modified");
  gtk_style_context_add_class(gtk_widget_get_style_context(mod_lbl), "muted");
  gtk_box_pack_start(GTK_BOX(sec_row), rec_lbl, TRUE, TRUE, 0);
  gtk_label_set_xalign(GTK_LABEL(rec_lbl), 0.0);
  gtk_box_pack_end(GTK_BOX(sec_row), mod_lbl, FALSE, FALSE, 24);
  gtk_box_pack_start(GTK_BOX(outer), sec_row, FALSE, FALSE, 0);

  GtkWidget *list_box = gtk_list_box_new();
  gtk_widget_set_name(list_box, "start-recent-list");
  gtk_list_box_set_selection_mode(GTK_LIST_BOX(list_box), GTK_SELECTION_NONE);
  gtk_style_context_add_class(gtk_widget_get_style_context(list_box),
                              "quiet-start-list");
  g_signal_connect(list_box, "row-activated",
                   G_CALLBACK(on_list_row_activated), a);
  gtk_box_pack_start(GTK_BOX(outer), list_box, FALSE, FALSE, 0);

  GtkWidget *empty_lbl = gtk_label_new("Loading recent drawings…");
  gtk_label_set_xalign(GTK_LABEL(empty_lbl), 0.0);
  gtk_widget_set_margin_top(empty_lbl, 16);
  gtk_widget_set_margin_bottom(empty_lbl, 16);
  gtk_style_context_add_class(gtk_widget_get_style_context(empty_lbl), "muted");
  gtk_box_pack_start(GTK_BOX(outer), empty_lbl, FALSE, FALSE, 0);

  GtkWidget *footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
  gtk_widget_set_margin_top(footer, 18);

  GtkWidget *tpl_btn = gtk_menu_button_new();
  gtk_button_set_label(GTK_BUTTON(tpl_btn), "Templates");
  gtk_widget_set_name(tpl_btn, "start-templates-btn");
  gtk_style_context_add_class(gtk_widget_get_style_context(tpl_btn),
                              "quiet-start-link");
  GtkWidget *tpl_pop = gtk_popover_new(tpl_btn);
  GtkWidget *tpl_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  gtk_container_set_border_width(GTK_CONTAINER(tpl_box), 8);
  const struct {
    const char *title;
    const char *label;
    int w, h;
  } presets[] = {
      {"Blank canvas", NULL, 0, 0},
      {"Phone frame (390 × 844)", "Phone screen", 390, 844},
      {"Desktop wireframe (1440 × 900)", "Desktop screen", 1440, 900},
  };
  for (guint i = 0; i < G_N_ELEMENTS(presets); i++) {
    GtkWidget *pb = gtk_button_new_with_label(presets[i].title);
    if (presets[i].label)
      g_object_set_data(G_OBJECT(pb), "tpl-label", (gpointer)presets[i].label);
    g_object_set_data(G_OBJECT(pb), "tpl-w", GINT_TO_POINTER(presets[i].w));
    g_object_set_data(G_OBJECT(pb), "tpl-h", GINT_TO_POINTER(presets[i].h));
    g_signal_connect(pb, "clicked", G_CALLBACK(on_template_choice), a);
    gtk_box_pack_start(GTK_BOX(tpl_box), pb, FALSE, FALSE, 0);
  }
  gtk_widget_show_all(tpl_box);
  gtk_container_add(GTK_CONTAINER(tpl_pop), tpl_box);
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(tpl_btn), tpl_pop);
  gtk_box_pack_start(GTK_BOX(footer), tpl_btn, FALSE, FALSE, 0);

  GtkWidget *recover_btn = gtk_button_new_with_label("Recover a drawing");
  gtk_widget_set_name(recover_btn, "start-recover-btn");
  gtk_style_context_add_class(gtk_widget_get_style_context(recover_btn),
                              "quiet-start-link");
  g_signal_connect(recover_btn, "clicked", G_CALLBACK(on_recover_clicked), a);
  gtk_box_pack_start(GTK_BOX(footer), recover_btn, FALSE, FALSE, 0);

  GtkWidget *count_lbl = gtk_label_new("0 drawings");
  gtk_style_context_add_class(gtk_widget_get_style_context(count_lbl), "muted");
  gtk_box_pack_end(GTK_BOX(footer), count_lbl, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(outer), footer, FALSE, FALSE, 0);

  gtk_container_add(GTK_CONTAINER(scroll), outer);
  gtk_widget_show_all(scroll);

  st->page = scroll;
  st->search_entry = search;
  st->new_btn = new_btn;
  st->open_btn = open_btn;
  st->list_box = list_box;
  st->empty_lbl = empty_lbl;
  st->count_lbl = count_lbl;
  st->templates_btn = tpl_btn;
  st->templates_pop = tpl_pop;
  st->recover_btn = recover_btn;
  return scroll;
}

void ui_start_show(App *a, gboolean initial_startup) {
  if (!a || !a->start || a->playing)
    return;
  UiStart *st = a->start;
  if (!initial_startup && st->hooks.cancel_inline_edit)
    st->hooks.cancel_inline_edit(a);
  ui_inspector_cancel_pending(a, NULL);
  if (!initial_startup && !st->visible) {
    st->has_camera = TRUE;
    st->cam_zoom = a->zoom;
    st->cam_pan_x = a->pan_x;
    st->cam_pan_y = a->pan_y;
    st->cam_w = a->width;
    st->cam_h = a->height;
  } else if (initial_startup) {
    st->has_camera = FALSE;
    st->needs_initial_fit = TRUE;
  }
  app_navigation_stop(a);
  st->visible = TRUE;
  ui_shell_select_page(a, "home");
  ui_shell_refresh(a);
  ui_start_refresh(a);
  start_discovery(a);
  if (st->new_btn)
    gtk_widget_grab_focus(st->new_btn);
}

void ui_start_show_editor(App *a, gboolean explicit_camera) {
  if (!a || !a->start)
    return;
  UiStart *st = a->start;
  cancel_discovery(st);
  if (st->templates_pop)
    gtk_popover_popdown(GTK_POPOVER(st->templates_pop));
  gboolean was_visible = st->visible;
  st->visible = FALSE;
  if (explicit_camera) {
    st->has_camera = FALSE;
    st->needs_initial_fit = FALSE;
  } else if (was_visible && st->has_camera) {
    st->needs_initial_fit = FALSE;
    a->zoom = st->cam_zoom > 0 ? st->cam_zoom : a->zoom;
    int target_w = a->width > 1 ? a->width : st->cam_w;
    int target_h = a->height > 1 ? a->height : st->cam_h;
    if (st->cam_w > 1 && st->cam_h > 1 && a->zoom > 0) {
      double world_cx = (st->cam_w / 2.0 - st->cam_pan_x) / a->zoom;
      double world_cy = (st->cam_h / 2.0 - st->cam_pan_y) / a->zoom;
      a->pan_x = target_w / 2.0 - world_cx * a->zoom;
      a->pan_y = target_h / 2.0 - world_cy * a->zoom;
    }
    st->has_camera = FALSE;
  }
  ui_shell_select_page(a, "editor");
  ui_shell_refresh(a);
  if (a->area && was_visible) {
    gtk_widget_grab_focus(a->area);
    app_navigation_changed(a);
    gtk_widget_queue_draw(a->area);
  }
}

gboolean ui_start_is_visible(App *a) {
  return a && a->start ? a->start->visible : FALSE;
}

void ui_start_refresh(App *a) {
  if (!a || !a->start)
    return;
  GtkWidget *theme_btn = ui_shell_home_theme_button(a);
  if (theme_btn)
    gtk_button_set_label(GTK_BUTTON(theme_btn),
                         ui_theme_is_light(a) ? "☀ Light" : "☾ Dark");
  GtkWidget *ret_btn = ui_shell_return_button(a);
  if (ret_btn)
    gtk_widget_set_visible(ret_btn, a->start->visible && a->doc != NULL);
}

void ui_start_on_editor_allocated(App *a) {
  if (!a || !a->start)
    return;
  UiStart *st = a->start;
  if (!st->visible && st->needs_initial_fit && a->width > 1 && a->height > 1) {
    st->needs_initial_fit = FALSE;
    if (st->hooks.fit_drawing)
      st->hooks.fit_drawing(a);
  }
}

gboolean ui_start_needs_initial_fit(App *a) {
  return a && a->start ? a->start->needs_initial_fit : FALSE;
}

gboolean ui_start_has_discovery_pending(App *a) {
  return a && a->start ? a->start->discovery_idle != 0 : FALSE;
}

void ui_start_discovery_counts(App *a, guint *queued, guint *candidates) {
  guint q = 0, c = 0;
  if (a && a->start && a->start->job) {
    q = a->start->job->files.length;
    c = a->start->job->candidates ? a->start->job->candidates->len : 0;
  }
  if (queued)
    *queued = q;
  if (candidates)
    *candidates = c;
}

guint ui_start_recent_count(App *a) {
  return a && a->start && a->start->entries ? a->start->entries->len : 0;
}

GtkWidget *ui_start_search_entry(App *a) {
  return a && a->start ? a->start->search_entry : NULL;
}
GtkWidget *ui_start_new_button(App *a) {
  return a && a->start ? a->start->new_btn : NULL;
}
GtkWidget *ui_start_open_button(App *a) {
  return a && a->start ? a->start->open_btn : NULL;
}
GtkWidget *ui_start_templates_button(App *a) {
  return a && a->start ? a->start->templates_btn : NULL;
}
GtkWidget *ui_start_recover_button(App *a) {
  return a && a->start ? a->start->recover_btn : NULL;
}
