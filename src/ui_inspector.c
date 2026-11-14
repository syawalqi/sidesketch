#include "ui_internal.h"
#include "visual.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static const char *insp_palette[] = {"#83baff", "#79e3bd", "#b5a4ff",
                                     "#f3c381", "#edf2f8"};

typedef enum {
  PROP_LABEL = 0,
  PROP_X,
  PROP_Y,
  PROP_W,
  PROP_H,
  PROP_RADIUS,
  PROP_OPACITY,
  PROP_STROKE,
  PROP_FILL,
  PROP_WIDTH,
  PROP_FONT,
  PROP_FONT_SIZE,
  PROP_COUNT
} PropId;

typedef struct {
  GtkWidget *entry;
  GtkWidget *box_wrap;
  PropId id;
  gboolean numeric;
  char *clean_text;
  double clean_num;
  gboolean has_clean_num;
  gboolean mixed;
  gboolean dirty;
} InspField;

struct UiInspector {
  App *app;
  UiHooks hooks;
  GtkWidget *panel;
  GtkWidget *header;
  GtkWidget *close_btn;
  GtkWidget *scroll;
  GtkWidget *content;

  GtkWidget *error_label;
  GtkWidget *summary;
  GtkWidget *subtitle;
  GtkWidget *label_row;

  GtkWidget *empty_box;
  GtkWidget *grid_check;
  GtkWidget *snap_check;

  GtkWidget *sel_box;
  GtkWidget *geo_note;
  GtkWidget *fill_swatch;
  GtkWidget *stroke_swatch;
  GtkWidget *swatch_btns[5];
  GtkWidget *fill_none_btn;
  GtkWidget *fill_tint_btn;
  GtkWidget *width_btns[3];
  GtkWidget *dash_btns[2];
  GtkWidget *paint_note;
  GtkWidget *paint_btn;

  GtkWidget *typo_box;
  GtkWidget *bold_btns[2];
  GtkWidget *align_btns[3];
  GtkWidget *typo_btn;

  GtkWidget *conn_box;
  GtkWidget *from_val;
  GtkWidget *to_val;
  GtkWidget *route_btns[2];

  GtkWidget *frame_box;
  GtkWidget *frame_start_btn;
  GtkWidget *frame_phone_btn;
  GtkWidget *frame_desk_btn;
  GtkWidget *frame_menu_btn;
  GtkWidget *frame_popover;

  GtkWidget *inter_box;
  GtkWidget *inter_val;
  GtkWidget *inter_btn;
  GtkWidget *inter_hint;

  InspField fields[PROP_COUNT];

  char *synced_doc_id;
  guint64 synced_doc_gen;
  guint64 synced_doc_rev;
  GPtrArray *synced_ids;
  GHashTable *synced_revs;

  int pending_id;
  guint64 pending_doc_gen;
  GHashTable *pending_revs;

  char *fill_preview;
  char *stroke_preview;
  gboolean fill_mixed_preview;
  gboolean stroke_mixed_preview;
  gboolean fill_grad_preview;

  gboolean built;
  gboolean sensitive;
  gboolean syncing;
  gboolean cancelling;
  gboolean force_reload;
};

static gboolean shape_is_connector(const Shape *s) {
  return s && (!strcmp(s->type, "line") || !strcmp(s->type, "arrow"));
}

static gboolean shape_is_pen_or_vec(const Shape *s) {
  return s && (!strcmp(s->type, "pen") || !strcmp(s->type, "vector"));
}

static gboolean shape_geo_writable(const Shape *s) {
  return s && !shape_is_connector(s) && !shape_is_pen_or_vec(s);
}

static gboolean shape_has_radius(const Shape *s) {
  return s && (!strcmp(s->type, "rectangle") || !strcmp(s->type, "rounded"));
}

static gboolean shape_has_fill_opacity(const Shape *s) {
  return s && !shape_is_connector(s) && strcmp(s->type, "pen") != 0;
}

static gboolean shape_has_typography(const Shape *s) {
  return s && !shape_is_pen_or_vec(s) && !shape_is_frame(s);
}

static const char *pretty_type(const char *t) {
  if (!t)
    return "Object";
  if (!strcmp(t, "rectangle"))
    return "Rectangle";
  if (!strcmp(t, "rounded"))
    return "Rounded rectangle";
  if (!strcmp(t, "ellipse"))
    return "Ellipse";
  if (!strcmp(t, "triangle"))
    return "Triangle";
  if (!strcmp(t, "diamond"))
    return "Diamond";
  if (!strcmp(t, "hexagon"))
    return "Hexagon";
  if (!strcmp(t, "line"))
    return "Line";
  if (!strcmp(t, "arrow"))
    return "Arrow";
  if (!strcmp(t, "pen"))
    return "Freehand";
  if (!strcmp(t, "text"))
    return "Text";
  if (!strcmp(t, "vector"))
    return "Icon";
  if (!strcmp(t, "frame"))
    return "Screen frame";
  return t;
}

static void fmt_num(double v, char *buf, size_t n) {
  if (fabs(v) < 0.005)
    v = 0;
  snprintf(buf, n, "%.2f", v);
  size_t len = strlen(buf);
  if (strchr(buf, '.')) {
    while (len > 0 && buf[len - 1] == '0')
      buf[--len] = '\0';
    if (len > 0 && buf[len - 1] == '.')
      buf[--len] = '\0';
  }
}

static gboolean parse_strict_double(const char *raw, double *out) {
  if (!raw)
    return FALSE;
  char *copy = g_strdup(raw);
  g_strstrip(copy);
  if (!*copy) {
    g_free(copy);
    return FALSE;
  }
  char *end = NULL;
  double val = g_ascii_strtod(copy, &end);
  gboolean ok = end && end != copy && *end == '\0' && isfinite(val);
  g_free(copy);
  if (ok)
    *out = val;
  return ok;
}

static GHashTable *copy_revs(GHashTable *src) {
  if (!src)
    return NULL;
  GHashTable *dst =
      g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
  GHashTableIter it;
  gpointer k, v;
  g_hash_table_iter_init(&it, src);
  while (g_hash_table_iter_next(&it, &k, &v)) {
    guint64 *val = g_new(guint64, 1);
    *val = *(guint64 *)v;
    g_hash_table_insert(dst, g_strdup(k), val);
  }
  return dst;
}

static guint64 lookup_rev(GHashTable *revs, const char *id, const Shape *s) {
  guint64 *p = revs ? g_hash_table_lookup(revs, id) : NULL;
  return p ? *p : (s ? s->rev : 0);
}

static void set_active_class(GtkWidget *w, gboolean active) {
  if (!w)
    return;
  GtkStyleContext *ctx = gtk_widget_get_style_context(w);
  if (active)
    gtk_style_context_add_class(ctx, "active");
  else
    gtk_style_context_remove_class(ctx, "active");
}

static void mark_field_invalid(InspField *f, gboolean invalid) {
  if (!f)
    return;
  GtkWidget *target = f->box_wrap ? f->box_wrap : f->entry;
  if (!target)
    return;
  GtkStyleContext *ctx = gtk_widget_get_style_context(target);
  if (invalid)
    gtk_style_context_add_class(ctx, "invalid");
  else
    gtk_style_context_remove_class(ctx, "invalid");
}

static void set_error(UiInspector *insp, const char *msg, InspField *bad_field) {
  if (!insp)
    return;
  for (int i = 0; i < PROP_COUNT; i++)
    mark_field_invalid(&insp->fields[i], &insp->fields[i] == bad_field);
  if (insp->error_label) {
    if (msg && *msg) {
      gtk_label_set_text(GTK_LABEL(insp->error_label), msg);
      gtk_widget_set_visible(insp->error_label, TRUE);
    } else {
      gtk_label_set_text(GTK_LABEL(insp->error_label), "");
      gtk_widget_set_visible(insp->error_label, FALSE);
    }
  }
  if (msg && *msg && insp->app && insp->app->status)
    gtk_label_set_text(GTK_LABEL(insp->app->status), msg);
}

static void clear_pending_edit(UiInspector *insp, const char *status_msg,
                               gboolean revert_widget) {
  if (!insp)
    return;
  gboolean had_dirty = FALSE;
  for (int i = 0; i < PROP_COUNT; i++) {
    InspField *f = &insp->fields[i];
    if (f->dirty)
      had_dirty = TRUE;
    if (revert_widget && f->entry && f->dirty) {
      gboolean prev_sync = insp->syncing;
      insp->syncing = TRUE;
      gtk_entry_set_text(GTK_ENTRY(f->entry), f->clean_text ? f->clean_text : "");
      insp->syncing = prev_sync;
    }
    f->dirty = FALSE;
    mark_field_invalid(f, FALSE);
  }
  insp->pending_id = -1;
  insp->pending_doc_gen = 0;
  g_clear_pointer(&insp->pending_revs, g_hash_table_unref);
  if (had_dirty && status_msg && *status_msg && insp->app && insp->app->status)
    gtk_label_set_text(GTK_LABEL(insp->app->status), status_msg);
}

static gboolean insp_apply_commands(UiInspector *insp, JsonArray *cmds,
                                    InspField *bad_field,
                                    gboolean keep_focus_on_error) {
  App *a = insp ? insp->app : NULL;
  if (!a || !a->doc || !cmds) {
    if (cmds)
      json_array_unref(cmds);
    return FALSE;
  }
  if (!json_array_get_length(cmds)) {
    json_array_unref(cmds);
    return TRUE;
  }
  if (a->playing || a->dragging || g_hash_table_size(a->locked)) {
    json_array_unref(cmds);
    set_error(insp, "Cannot edit while dragging, locked, or previewing.",
              bad_field);
    if (keep_focus_on_error && bad_field && bad_field->entry)
      gtk_widget_grab_focus(bad_field->entry);
    return FALSE;
  }
  GError *err = NULL;
  gboolean ok = app_apply(a, cmds, "human", &err);
  json_array_unref(cmds);
  if (ok) {
    set_error(insp, NULL, NULL);
    return TRUE;
  }
  const char *emsg = err ? err->message : "Property update failed.";
  gboolean conflict = err && strstr(err->message, "CONFLICT:") != NULL;
  if (conflict) {
    clear_pending_edit(insp, NULL, FALSE);
    insp->force_reload = TRUE;
    set_error(insp, "Conflict: modified externally — values reloaded.", NULL);
    ui_inspector_refresh(a);
  } else {
    set_error(insp, emsg, bad_field);
    if (keep_focus_on_error && bad_field && bad_field->entry)
      gtk_widget_grab_focus(bad_field->entry);
  }
  g_clear_error(&err);
  return FALSE;
}

static JsonNode *make_update_cmd(const Shape *s, guint64 exp_rev,
                                 JsonObject **out_changes) {
  JsonNode *n = json_object_node();
  JsonObject *o = json_node_get_object(n);
  JsonObject *ch = json_object_new();
  json_object_set_string_member(o, "op", "update");
  json_object_set_string_member(o, "id", s->id);
  json_object_set_int_member(o, "expected_revision", (gint64)exp_rev);
  json_object_set_object_member(o, "changes", ch);
  *out_changes = ch;
  return n;
}

static gboolean selection_matches(UiInspector *insp, GHashTable *sel) {
  if (!insp->synced_ids || !sel)
    return FALSE;
  if (insp->synced_ids->len != g_hash_table_size(sel))
    return FALSE;
  for (guint i = 0; i < insp->synced_ids->len; i++)
    if (!g_hash_table_contains(sel, insp->synced_ids->pdata[i]))
      return FALSE;
  return TRUE;
}

static gboolean field_matches_pending(UiInspector *insp, PropId id) {
  return insp->pending_id == (int)id && insp->fields[id].dirty &&
         insp->pending_doc_gen == insp->app->doc->generation;
}

static gboolean commit_field(UiInspector *insp, InspField *f,
                             gboolean keep_focus_on_error) {
  if (!insp || !insp->app || !insp->app->doc || !f || !f->entry)
    return TRUE;
  App *a = insp->app;
  if (!f->dirty)
    return TRUE;
  if (!insp->synced_ids || !insp->synced_ids->len ||
      (insp->pending_doc_gen && insp->pending_doc_gen != a->doc->generation)) {
    clear_pending_edit(insp, "Pending property edit cancelled.", TRUE);
    return TRUE;
  }
  GHashTable *revs =
      insp->pending_revs ? insp->pending_revs : insp->synced_revs;
  const char *raw = gtk_entry_get_text(GTK_ENTRY(f->entry));

  double num = 0;
  if (f->numeric) {
    if (!parse_strict_double(raw, &num)) {
      set_error(insp, "Enter a valid number.", f);
      if (keep_focus_on_error)
        gtk_widget_grab_focus(f->entry);
      return FALSE;
    }
    if (!f->mixed && f->has_clean_num && fabs(num - f->clean_num) < 1e-9) {
      clear_pending_edit(insp, NULL, TRUE);
      set_error(insp, NULL, NULL);
      return TRUE;
    }
  } else if (!f->mixed && f->clean_text && !strcmp(raw, f->clean_text)) {
    clear_pending_edit(insp, NULL, TRUE);
    set_error(insp, NULL, NULL);
    return TRUE;
  }

  JsonArray *cmds = commands_new();
  if (f->id == PROP_X || f->id == PROP_Y || f->id == PROP_W ||
      f->id == PROP_H) {
    if (insp->synced_ids->len != 1) {
      json_array_unref(cmds);
      clear_pending_edit(insp, NULL, TRUE);
      return TRUE;
    }
    const char *id = insp->synced_ids->pdata[0];
    Shape *s = doc_find(a->doc, id);
    if (!s || !shape_geo_writable(s)) {
      json_array_unref(cmds);
      clear_pending_edit(insp, "Target object unavailable.", TRUE);
      insp->force_reload = TRUE;
      ui_inspector_refresh(a);
      return TRUE;
    }
    guint64 erev = lookup_rev(revs, id, s);
    if (f->id == PROP_X || f->id == PROP_Y) {
      double dx = f->id == PROP_X ? num - s->x : 0;
      double dy = f->id == PROP_Y ? num - s->y : 0;
      if (erev == s->rev && fabs(dx) < 1e-9 && fabs(dy) < 1e-9) {
        json_array_unref(cmds);
        clear_pending_edit(insp, NULL, TRUE);
        set_error(insp, NULL, NULL);
        return TRUE;
      }
      JsonNode *n = json_object_node();
      JsonObject *o = json_node_get_object(n);
      json_object_set_string_member(o, "op", "move");
      json_object_set_string_member(o, "id", id);
      json_object_set_int_member(o, "expected_revision", (gint64)erev);
      if (f->id == PROP_X)
        json_object_set_double_member(o, "dx", dx);
      if (f->id == PROP_Y)
        json_object_set_double_member(o, "dy", dy);
      commands_add(cmds, n);
    } else {
      double cur = f->id == PROP_W ? s->w : s->h;
      if (erev == s->rev && fabs(num - cur) < 1e-9) {
        json_array_unref(cmds);
        clear_pending_edit(insp, NULL, TRUE);
        set_error(insp, NULL, NULL);
        return TRUE;
      }
      JsonNode *n = json_object_node();
      JsonObject *o = json_node_get_object(n), *ch = json_object_new();
      json_object_set_string_member(o, "op", "resize");
      json_object_set_string_member(o, "id", id);
      json_object_set_int_member(o, "expected_revision", (gint64)erev);
      json_object_set_double_member(ch, f->id == PROP_W ? "w" : "h", num);
      json_object_set_object_member(o, "changes", ch);
      commands_add(cmds, n);
    }
  } else {
    for (guint i = 0; i < insp->synced_ids->len; i++) {
      const char *id = insp->synced_ids->pdata[i];
      Shape *s = doc_find(a->doc, id);
      if (!s)
        continue;
      if (f->id == PROP_RADIUS && !shape_has_radius(s))
        continue;
      if (f->id == PROP_OPACITY && !shape_has_fill_opacity(s))
        continue;
      if ((f->id == PROP_FONT || f->id == PROP_FONT_SIZE) &&
          !shape_has_typography(s))
        continue;
      guint64 erev = lookup_rev(revs, id, s);
      gboolean same_live = FALSE;
      if (erev == s->rev) {
        if (f->id == PROP_LABEL)
          same_live = !strcmp(s->label, raw);
        else if (f->id == PROP_RADIUS)
          same_live =
              fabs(visual_radius(s->visual, !strcmp(s->type, "rounded") ? 16 : 0) -
                   num) < 1e-9;
        else if (f->id == PROP_OPACITY)
          same_live = fabs(s->fill_opacity * 100.0 - num) < 1e-9;
        else if (f->id == PROP_STROKE)
          same_live = !strcmp(s->stroke, raw);
        else if (f->id == PROP_FILL)
          same_live = !strcmp(s->fill, raw) && !visual_has_gradient(s->visual);
        else if (f->id == PROP_WIDTH)
          same_live = fabs(s->width - num) < 1e-9;
        else if (f->id == PROP_FONT)
          same_live = !strcmp(s->font, raw);
        else if (f->id == PROP_FONT_SIZE)
          same_live = fabs(s->font_size - num) < 1e-9;
      }
      if (same_live)
        continue;
      JsonObject *ch = NULL;
      JsonNode *n = make_update_cmd(s, erev, &ch);
      if (f->id == PROP_LABEL)
        json_object_set_string_member(ch, "label", raw);
      else if (f->id == PROP_RADIUS)
        json_object_set_double_member(ch, "corner_radius", num);
      else if (f->id == PROP_OPACITY)
        json_object_set_double_member(ch, "fill_opacity", num / 100.0);
      else if (f->id == PROP_STROKE)
        json_object_set_string_member(ch, "stroke", raw);
      else if (f->id == PROP_FILL)
        json_object_set_string_member(ch, "fill", raw);
      else if (f->id == PROP_WIDTH)
        json_object_set_double_member(ch, "width", num);
      else if (f->id == PROP_FONT)
        json_object_set_string_member(ch, "font", raw);
      else if (f->id == PROP_FONT_SIZE)
        json_object_set_double_member(ch, "font_size", num);
      commands_add(cmds, n);
    }
    if (!json_array_get_length(cmds)) {
      json_array_unref(cmds);
      clear_pending_edit(insp, NULL, TRUE);
      set_error(insp, NULL, NULL);
      return TRUE;
    }
  }

  gboolean ok = insp_apply_commands(insp, cmds, f, keep_focus_on_error);
  if (ok) {
    if (f->id == PROP_STROKE) {
      g_free(a->stroke);
      a->stroke = g_strdup(raw);
    } else if (f->id == PROP_FILL) {
      g_free(a->fill);
      a->fill = g_strdup(raw);
    } else if (f->id == PROP_WIDTH) {
      a->line_width = num;
    }
    clear_pending_edit(insp, NULL, FALSE);
    insp->force_reload = TRUE;
    ui_inspector_refresh(a);
  }
  return ok;
}

static void on_entry_changed(GtkEditable *ed, gpointer data) {
  UiInspector *insp = g_object_get_data(G_OBJECT(ed), "insp");
  InspField *f = data;
  if (!insp || insp->syncing || insp->cancelling || !insp->app ||
      !insp->app->doc)
    return;
  const char *txt = gtk_entry_get_text(GTK_ENTRY(ed));
  gboolean dirty = g_strcmp0(txt, f->clean_text ? f->clean_text : "") != 0;
  f->dirty = dirty;
  if (dirty) {
    if (insp->pending_id != (int)f->id) {
      insp->pending_id = (int)f->id;
      insp->pending_doc_gen = insp->app->doc->generation;
      g_clear_pointer(&insp->pending_revs, g_hash_table_unref);
      insp->pending_revs = copy_revs(insp->synced_revs);
    }
  } else {
    mark_field_invalid(f, FALSE);
    if (insp->pending_id == (int)f->id) {
      insp->pending_id = -1;
      insp->pending_doc_gen = 0;
      g_clear_pointer(&insp->pending_revs, g_hash_table_unref);
      set_error(insp, NULL, NULL);
    }
  }
}

static void on_entry_activate(GtkEntry *e, gpointer data) {
  UiInspector *insp = g_object_get_data(G_OBJECT(e), "insp");
  InspField *f = data;
  if (!insp || insp->syncing || insp->cancelling)
    return;
  commit_field(insp, f, TRUE);
}

static gboolean on_entry_focus_out(GtkWidget *w, GdkEventFocus *e,
                                   gpointer data) {
  (void)e;
  UiInspector *insp = g_object_get_data(G_OBJECT(w), "insp");
  InspField *f = data;
  if (!insp || insp->syncing || insp->cancelling || !insp->built ||
      !gtk_widget_get_visible(insp->panel) ||
      gtk_widget_in_destruction(insp->panel) || !f->dirty)
    return FALSE;
  commit_field(insp, f, FALSE);
  return FALSE;
}

static void apply_quick_attr(UiInspector *insp, const char *attr,
                             const char *sval, double dval, gboolean bval,
                             int kind) {
  /* kind: 0 = string, 1 = double, 2 = bool, 3 = tinted fill (per-shape stroke) */
  if (!insp || !insp->app || !insp->app->doc || insp->syncing ||
      !insp->synced_ids || !insp->synced_ids->len)
    return;
  App *a = insp->app;
  JsonArray *cmds = commands_new();
  for (guint i = 0; i < insp->synced_ids->len; i++) {
    const char *id = insp->synced_ids->pdata[i];
    Shape *s = doc_find(a->doc, id);
    if (!s)
      continue;
    if ((!strcmp(attr, "bold") || !strcmp(attr, "align")) &&
        !shape_has_typography(s))
      continue;
    if (!strcmp(attr, "elbow") && !shape_is_connector(s))
      continue;
    guint64 erev = lookup_rev(insp->synced_revs, id, s);
    JsonObject *ch = NULL;
    JsonNode *n = make_update_cmd(s, erev, &ch);
    if (kind == 0)
      json_object_set_string_member(ch, attr, sval);
    else if (kind == 1)
      json_object_set_double_member(ch, attr, dval);
    else if (kind == 2)
      json_object_set_boolean_member(ch, attr, bval);
    else
      json_object_set_string_member(ch, "fill", s->stroke);
    commands_add(cmds, n);
  }
  if (insp_apply_commands(insp, cmds, NULL, FALSE)) {
    if (!strcmp(attr, "stroke") && sval) {
      g_free(a->stroke);
      a->stroke = g_strdup(sval);
    } else if (!strcmp(attr, "fill")) {
      g_free(a->fill);
      a->fill = g_strdup(kind == 3 ? a->stroke : sval);
    } else if (!strcmp(attr, "width")) {
      a->line_width = dval;
    } else if (!strcmp(attr, "dashed")) {
      a->dashed = bval;
    }
    insp->force_reload = TRUE;
    ui_inspector_refresh(a);
  }
}

static void on_swatch_clicked(GtkButton *b, gpointer data) {
  UiInspector *insp = data;
  const char *c = g_object_get_data(G_OBJECT(b), "color");
  if (c)
    apply_quick_attr(insp, "stroke", c, 0, FALSE, 0);
}

static void on_fill_btn_clicked(GtkButton *b, gpointer data) {
  UiInspector *insp = data;
  gboolean tinted = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "tinted"));
  if (tinted)
    apply_quick_attr(insp, "fill", NULL, 0, FALSE, 3);
  else
    apply_quick_attr(insp, "fill", "none", 0, FALSE, 0);
}

static void on_width_btn_clicked(GtkButton *b, gpointer data) {
  UiInspector *insp = data;
  int w = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "width"));
  apply_quick_attr(insp, "width", NULL, (double)w, FALSE, 1);
}

static void on_dash_btn_clicked(GtkButton *b, gpointer data) {
  UiInspector *insp = data;
  gboolean d = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "dashed"));
  apply_quick_attr(insp, "dashed", NULL, 0, d, 2);
}

static void on_bold_btn_clicked(GtkButton *b, gpointer data) {
  UiInspector *insp = data;
  gboolean bold = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "bold"));
  apply_quick_attr(insp, "bold", NULL, 0, bold, 2);
}

static void on_align_btn_clicked(GtkButton *b, gpointer data) {
  UiInspector *insp = data;
  const char *al = g_object_get_data(G_OBJECT(b), "align");
  if (al)
    apply_quick_attr(insp, "align", al, 0, FALSE, 0);
}

static void on_route_btn_clicked(GtkButton *b, gpointer data) {
  UiInspector *insp = data;
  gboolean elbow = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "elbow"));
  apply_quick_attr(insp, "elbow", NULL, 0, elbow, 2);
}

static void on_frame_preset_clicked(GtkButton *b, gpointer data) {
  UiInspector *insp = data;
  int pw = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "pw"));
  int ph = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "ph"));
  if (!insp || !insp->app || !insp->app->doc || !insp->synced_ids ||
      insp->synced_ids->len != 1)
    return;
  const char *id = insp->synced_ids->pdata[0];
  Shape *s = doc_find(insp->app->doc, id);
  if (!s || !shape_is_frame(s))
    return;
  guint64 erev = lookup_rev(insp->synced_revs, id, s);
  JsonArray *cmds = commands_new();
  JsonNode *n = json_object_node();
  JsonObject *o = json_node_get_object(n), *ch = json_object_new();
  json_object_set_string_member(o, "op", "resize");
  json_object_set_string_member(o, "id", id);
  json_object_set_int_member(o, "expected_revision", (gint64)erev);
  json_object_set_double_member(ch, "w", pw);
  json_object_set_double_member(ch, "h", ph);
  json_object_set_object_member(o, "changes", ch);
  commands_add(cmds, n);
  if (insp_apply_commands(insp, cmds, NULL, FALSE)) {
    insp->force_reload = TRUE;
    ui_inspector_refresh(insp->app);
  }
}

static void on_frame_start_clicked(GtkButton *b, gpointer data) {
  (void)b;
  UiInspector *insp = data;
  if (insp && insp->app)
    prototype_set_start(insp->app);
}

static void on_inter_clicked(GtkButton *b, gpointer data) {
  (void)b;
  UiInspector *insp = data;
  if (insp && insp->app)
    prototype_edit_interaction(insp->app);
}

static void on_close_clicked(GtkButton *b, gpointer data) {
  (void)b;
  UiInspector *insp = data;
  if (insp && insp->app)
    ui_shell_set_properties(insp->app, FALSE, TRUE);
}

static void on_action_btn(GtkButton *b, gpointer data) {
  UiInspector *insp = data;
  const char *act = g_object_get_data(G_OBJECT(b), "action");
  if (insp && insp->app && act && insp->hooks.trigger_action)
    insp->hooks.trigger_action(insp->app, act);
}

static void on_proto_start_clicked(GtkButton *b, gpointer data) {
  (void)b;
  UiInspector *insp = data;
  if (insp && insp->app)
    ui_shell_set_objects(insp->app, TRUE, TRUE, FALSE);
}

static void on_grid_toggled(GtkToggleButton *b, gpointer data) {
  UiInspector *insp = data;
  if (!insp || !insp->app || insp->syncing)
    return;
  insp->app->grid = gtk_toggle_button_get_active(b);
  if (insp->hooks.save_settings)
    insp->hooks.save_settings(insp->app);
  app_refresh(insp->app);
}

static void on_snap_toggled(GtkToggleButton *b, gpointer data) {
  UiInspector *insp = data;
  if (!insp || !insp->app || insp->syncing)
    return;
  insp->app->snap = gtk_toggle_button_get_active(b);
  if (insp->hooks.save_settings)
    insp->hooks.save_settings(insp->app);
}

static gboolean draw_swatch(GtkWidget *w, cairo_t *cr, gpointer data) {
  UiInspector *insp = data;
  gboolean is_fill = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "is-fill"));
  const char *val = is_fill ? insp->fill_preview : insp->stroke_preview;
  gboolean mixed =
      is_fill ? insp->fill_mixed_preview : insp->stroke_mixed_preview;
  gboolean grad = is_fill && insp->fill_grad_preview;
  gboolean light = ui_theme_is_light(insp->app);
  int ww = gtk_widget_get_allocated_width(w);
  int hh = gtk_widget_get_allocated_height(w);
  if (mixed) {
    if (light)
      cairo_set_source_rgb(cr, 0.84, 0.86, 0.85);
    else
      cairo_set_source_rgb(cr, 0.22, 0.24, 0.25);
    cairo_rectangle(cr, 1, 1, ww - 2, hh - 2);
    cairo_fill(cr);
    if (light)
      cairo_set_source_rgb(cr, 0.38, 0.42, 0.40);
    else
      cairo_set_source_rgb(cr, 0.69, 0.71, 0.70);
    cairo_move_to(cr, 3, hh - 3);
    cairo_line_to(cr, ww - 3, 3);
    cairo_stroke(cr);
  } else if (grad) {
    cairo_pattern_t *pat = cairo_pattern_create_linear(0, 0, ww, hh);
    cairo_pattern_add_color_stop_rgb(pat, 0, 0.51, 0.73, 1.0);
    cairo_pattern_add_color_stop_rgb(pat, 1, 0.47, 0.89, 0.74);
    cairo_set_source(cr, pat);
    cairo_rectangle(cr, 1, 1, ww - 2, hh - 2);
    cairo_fill(cr);
    cairo_pattern_destroy(pat);
  } else if (!val || !strcmp(val, "none")) {
    if (light)
      cairo_set_source_rgb(cr, 0.98, 0.98, 0.97);
    else
      cairo_set_source_rgb(cr, 0.11, 0.11, 0.12);
    cairo_rectangle(cr, 1, 1, ww - 2, hh - 2);
    cairo_fill(cr);
    if (light)
      cairo_set_source_rgb(cr, 0.76, 0.24, 0.26);
    else
      cairo_set_source_rgb(cr, 0.85, 0.35, 0.35);
    cairo_set_line_width(cr, 1.4);
    cairo_move_to(cr, 3, hh - 3);
    cairo_line_to(cr, ww - 3, 3);
    cairo_stroke(cr);
  } else {
    GdkRGBA rgba;
    if (gdk_rgba_parse(&rgba, val)) {
      gdk_cairo_set_source_rgba(cr, &rgba);
      cairo_rectangle(cr, 1, 1, ww - 2, hh - 2);
      cairo_fill(cr);
    }
  }
  cairo_set_source_rgba(cr, 0.56, 0.61, 0.60, 0.85);
  cairo_set_line_width(cr, 1.0);
  cairo_rectangle(cr, 0.5, 0.5, ww - 1, hh - 1);
  cairo_stroke(cr);
  return FALSE;
}

static void wire_field_entry(UiInspector *insp, PropId id, GtkWidget *entry,
                             GtkWidget *box_wrap, gboolean numeric) {
  InspField *f = &insp->fields[id];
  f->id = id;
  f->entry = entry;
  f->box_wrap = box_wrap;
  f->numeric = numeric;
  g_object_set_data(G_OBJECT(entry), "insp", insp);
  g_signal_connect(entry, "changed", G_CALLBACK(on_entry_changed), f);
  g_signal_connect(entry, "activate", G_CALLBACK(on_entry_activate), f);
  g_signal_connect(entry, "focus-out-event", G_CALLBACK(on_entry_focus_out), f);
}

static GtkWidget *make_tagged_field(UiInspector *insp, PropId id,
                                    const char *tag, const char *name,
                                    const char *atk_name, gboolean numeric) {
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_style_context_add_class(gtk_widget_get_style_context(box),
                              "quiet-field-box");
  GtkWidget *lbl = gtk_label_new(tag);
  gtk_style_context_add_class(gtk_widget_get_style_context(lbl),
                              "quiet-field-tag");
  gtk_box_pack_start(GTK_BOX(box), lbl, FALSE, FALSE, 0);

  GtkWidget *e = gtk_entry_new();
  gtk_entry_set_width_chars(GTK_ENTRY(e), 5);
  gtk_widget_set_name(e, name);
  atk_object_set_name(gtk_widget_get_accessible(e), atk_name);
  gtk_box_pack_start(GTK_BOX(box), e, TRUE, TRUE, 0);
  wire_field_entry(insp, id, e, box, numeric);
  return box;
}

static GtkWidget *make_sec_label(const char *text) {
  GtkWidget *l = gtk_label_new(text);
  gtk_label_set_xalign(GTK_LABEL(l), 0);
  gtk_style_context_add_class(gtk_widget_get_style_context(l),
                              "quiet-insp-sec");
  return l;
}

static GtkWidget *make_seg_btn(const char *label, const char *atk,
                               GCallback cb, UiInspector *insp) {
  GtkWidget *b = gtk_button_new_with_label(label);
  if (atk)
    atk_object_set_name(gtk_widget_get_accessible(b), atk);
  g_signal_connect(b, "clicked", cb, insp);
  return b;
}

static void set_field_state(UiInspector *insp, PropId id, const char *text,
                            gboolean has_num, double num, gboolean mixed,
                            gboolean sensitive, gboolean editable) {
  if (field_matches_pending(insp, id)) {
    /* Preserve focused/dirty pending edit across non-conflicting refreshes. */
    gtk_widget_set_sensitive(insp->fields[id].entry, sensitive);
    if (insp->fields[id].box_wrap)
      gtk_widget_set_sensitive(insp->fields[id].box_wrap, sensitive);
    return;
  }
  InspField *f = &insp->fields[id];
  g_free(f->clean_text);
  f->clean_text = g_strdup(text ? text : "");
  f->has_clean_num = has_num;
  f->clean_num = num;
  f->mixed = mixed;
  f->dirty = FALSE;
  mark_field_invalid(f, FALSE);
  gtk_entry_set_placeholder_text(GTK_ENTRY(f->entry), mixed ? "Mixed" : NULL);
  gtk_entry_set_text(GTK_ENTRY(f->entry), f->clean_text);
  gtk_editable_set_editable(GTK_EDITABLE(f->entry), editable);
  gtk_widget_set_sensitive(f->entry, sensitive);
  if (f->box_wrap)
    gtk_widget_set_sensitive(f->box_wrap, sensitive);
}

static void ensure_built(UiInspector *insp) {
  if (!insp || insp->built)
    return;
  insp->built = TRUE;
  insp->pending_id = -1;

  GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER,
                                 GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(scroll),
                                                  FALSE);

  GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_container_set_border_width(GTK_CONTAINER(content), 10);

  GtkWidget *err = gtk_label_new("");
  gtk_label_set_xalign(GTK_LABEL(err), 0);
  gtk_label_set_line_wrap(GTK_LABEL(err), TRUE);
  gtk_style_context_add_class(gtk_widget_get_style_context(err),
                              "quiet-insp-error");
  gtk_widget_set_no_show_all(err, TRUE);
  gtk_widget_hide(err);
  gtk_box_pack_start(GTK_BOX(content), err, FALSE, FALSE, 0);

  GtkWidget *summary = gtk_label_new("No selection");
  gtk_label_set_xalign(GTK_LABEL(summary), 0);
  gtk_label_set_ellipsize(GTK_LABEL(summary), PANGO_ELLIPSIZE_END);
  gtk_style_context_add_class(gtk_widget_get_style_context(summary),
                              "quiet-insp-title");
  gtk_box_pack_start(GTK_BOX(content), summary, FALSE, FALSE, 0);

  GtkWidget *sub =
      gtk_label_new("Select objects on canvas to edit style and geometry.");
  gtk_label_set_xalign(GTK_LABEL(sub), 0);
  gtk_label_set_line_wrap(GTK_LABEL(sub), TRUE);
  gtk_style_context_add_class(gtk_widget_get_style_context(sub),
                              "quiet-insp-sub");
  gtk_box_pack_start(GTK_BOX(content), sub, FALSE, FALSE, 0);

  GtkWidget *label_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget *lbl_tag = gtk_label_new("Label");
  gtk_style_context_add_class(gtk_widget_get_style_context(lbl_tag),
                              "quiet-insp-muted");
  gtk_box_pack_start(GTK_BOX(label_row), lbl_tag, FALSE, FALSE, 0);
  GtkWidget *lbl_entry = gtk_entry_new();
  gtk_widget_set_name(lbl_entry, "prop-label");
  atk_object_set_name(gtk_widget_get_accessible(lbl_entry), "Property Label");
  gtk_style_context_add_class(gtk_widget_get_style_context(lbl_entry),
                              "quiet-insp-entry");
  gtk_box_pack_start(GTK_BOX(label_row), lbl_entry, TRUE, TRUE, 0);
  wire_field_entry(insp, PROP_LABEL, lbl_entry, NULL, FALSE);
  gtk_box_pack_start(GTK_BOX(content), label_row, FALSE, FALSE, 0);

  /* Empty-selection box: grid/snap + quick navigation actions. */
  GtkWidget *empty_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_box_pack_start(GTK_BOX(empty_box),
                     gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE,
                     FALSE, 2);
  gtk_box_pack_start(GTK_BOX(empty_box), make_sec_label("Canvas"), FALSE, FALSE,
                     0);
  GtkWidget *grid_chk = gtk_check_button_new_with_label("Show dot grid");
  atk_object_set_name(gtk_widget_get_accessible(grid_chk),
                      "Property show grid");
  g_signal_connect(grid_chk, "toggled", G_CALLBACK(on_grid_toggled), insp);
  gtk_box_pack_start(GTK_BOX(empty_box), grid_chk, FALSE, FALSE, 0);

  GtkWidget *snap_chk =
      gtk_check_button_new_with_label("Snap to grid (24 units)");
  atk_object_set_name(gtk_widget_get_accessible(snap_chk),
                      "Property snap grid");
  g_signal_connect(snap_chk, "toggled", G_CALLBACK(on_snap_toggled), insp);
  gtk_box_pack_start(GTK_BOX(empty_box), snap_chk, FALSE, FALSE, 0);

  GtkWidget *fit_btn = gtk_button_new_with_label("Fit drawing");
  gtk_style_context_add_class(gtk_widget_get_style_context(fit_btn),
                              "quiet-insp-btn");
  g_object_set_data(G_OBJECT(fit_btn), "action", "fit");
  g_signal_connect(fit_btn, "clicked", G_CALLBACK(on_action_btn), insp);
  gtk_box_pack_start(GTK_BOX(empty_box), fit_btn, FALSE, FALSE, 0);

  GtkWidget *screens_btn = gtk_button_new_with_label("Show Objects / Screens…");
  gtk_style_context_add_class(gtk_widget_get_style_context(screens_btn),
                              "quiet-insp-btn");
  g_signal_connect(screens_btn, "clicked", G_CALLBACK(on_proto_start_clicked),
                   insp);
  gtk_box_pack_start(GTK_BOX(empty_box), screens_btn, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(content), empty_box, FALSE, FALSE, 0);

  /* Selection body */
  GtkWidget *sel_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_box_pack_start(GTK_BOX(sel_box),
                     gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE,
                     FALSE, 2);
  gtk_box_pack_start(GTK_BOX(sel_box), make_sec_label("Layout"), FALSE, FALSE,
                     0);

  GtkWidget *geo_grid = gtk_grid_new();
  gtk_grid_set_row_spacing(GTK_GRID(geo_grid), 6);
  gtk_grid_set_column_spacing(GTK_GRID(geo_grid), 6);
  gtk_grid_set_column_homogeneous(GTK_GRID(geo_grid), TRUE);
  gtk_grid_attach(
      GTK_GRID(geo_grid),
      make_tagged_field(insp, PROP_X, "X", "prop-x", "Property X", TRUE), 0, 0,
      1, 1);
  gtk_grid_attach(
      GTK_GRID(geo_grid),
      make_tagged_field(insp, PROP_Y, "Y", "prop-y", "Property Y", TRUE), 1, 0,
      1, 1);
  gtk_grid_attach(
      GTK_GRID(geo_grid),
      make_tagged_field(insp, PROP_W, "W", "prop-w", "Property W", TRUE), 0, 1,
      1, 1);
  gtk_grid_attach(
      GTK_GRID(geo_grid),
      make_tagged_field(insp, PROP_H, "H", "prop-h", "Property H", TRUE), 1, 1,
      1, 1);
  gtk_grid_attach(GTK_GRID(geo_grid),
                  make_tagged_field(insp, PROP_RADIUS, "R", "prop-radius",
                                    "Property Radius", TRUE),
                  0, 2, 1, 1);
  gtk_grid_attach(GTK_GRID(geo_grid),
                  make_tagged_field(insp, PROP_OPACITY, "%", "prop-opacity",
                                    "Property Fill opacity", TRUE),
                  1, 2, 1, 1);
  gtk_box_pack_start(GTK_BOX(sel_box), geo_grid, FALSE, FALSE, 0);

  GtkWidget *geo_note = gtk_label_new("");
  gtk_label_set_xalign(GTK_LABEL(geo_note), 0);
  gtk_label_set_line_wrap(GTK_LABEL(geo_note), TRUE);
  gtk_style_context_add_class(gtk_widget_get_style_context(geo_note),
                              "quiet-insp-muted");
  gtk_box_pack_start(GTK_BOX(sel_box), geo_note, FALSE, FALSE, 0);

  /* Appearance */
  gtk_box_pack_start(GTK_BOX(sel_box),
                     gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE,
                     FALSE, 2);
  gtk_box_pack_start(GTK_BOX(sel_box), make_sec_label("Appearance"), FALSE,
                     FALSE, 0);

  GtkWidget *sw_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  for (int i = 0; i < 5; i++) {
    GtkWidget *b = gtk_button_new();
    GtkWidget *dot = gtk_label_new("●");
    char *markup = g_strdup_printf(
        "<span foreground='%s' size='16000'>●</span>", insp_palette[i]);
    gtk_label_set_markup(GTK_LABEL(dot), markup);
    g_free(markup);
    gtk_container_add(GTK_CONTAINER(b), dot);
    gtk_style_context_add_class(gtk_widget_get_style_context(b), "swatch");
    gtk_widget_set_tooltip_text(b, insp_palette[i]);
    char *an = g_strdup_printf("Stroke %s", insp_palette[i]);
    atk_object_set_name(gtk_widget_get_accessible(b), an);
    g_free(an);
    g_object_set_data(G_OBJECT(b), "color", (gpointer)insp_palette[i]);
    g_signal_connect(b, "clicked", G_CALLBACK(on_swatch_clicked), insp);
    gtk_box_pack_start(GTK_BOX(sw_row), b, TRUE, TRUE, 0);
    insp->swatch_btns[i] = b;
  }
  gtk_box_pack_start(GTK_BOX(sel_box), sw_row, FALSE, FALSE, 0);

  /* Fill row */
  GtkWidget *fill_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget *flbl = gtk_label_new("Fill");
  gtk_widget_set_size_request(flbl, 44, -1);
  gtk_label_set_xalign(GTK_LABEL(flbl), 0);
  gtk_box_pack_start(GTK_BOX(fill_row), flbl, FALSE, FALSE, 0);
  GtkWidget *fsw = gtk_drawing_area_new();
  gtk_widget_set_size_request(fsw, 18, 18);
  g_object_set_data(G_OBJECT(fsw), "is-fill", GINT_TO_POINTER(1));
  g_signal_connect(fsw, "draw", G_CALLBACK(draw_swatch), insp);
  gtk_box_pack_start(GTK_BOX(fill_row), fsw, FALSE, FALSE, 0);
  GtkWidget *fe = gtk_entry_new();
  gtk_widget_set_name(fe, "prop-fill");
  atk_object_set_name(gtk_widget_get_accessible(fe), "Property Fill");
  gtk_entry_set_width_chars(GTK_ENTRY(fe), 8);
  gtk_style_context_add_class(gtk_widget_get_style_context(fe),
                              "quiet-insp-entry");
  wire_field_entry(insp, PROP_FILL, fe, NULL, FALSE);
  gtk_box_pack_start(GTK_BOX(fill_row), fe, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(sel_box), fill_row, FALSE, FALSE, 0);

  GtkWidget *fill_seg = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_box_set_homogeneous(GTK_BOX(fill_seg), TRUE);
  gtk_style_context_add_class(gtk_widget_get_style_context(fill_seg),
                              "quiet-seg");
  insp->fill_none_btn =
      make_seg_btn("None", "Fill None", G_CALLBACK(on_fill_btn_clicked), insp);
  g_object_set_data(G_OBJECT(insp->fill_none_btn), "tinted", GINT_TO_POINTER(0));
  insp->fill_tint_btn = make_seg_btn("Tinted", "Fill Tinted",
                                     G_CALLBACK(on_fill_btn_clicked), insp);
  g_object_set_data(G_OBJECT(insp->fill_tint_btn), "tinted", GINT_TO_POINTER(1));
  gtk_box_pack_start(GTK_BOX(fill_seg), insp->fill_none_btn, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(fill_seg), insp->fill_tint_btn, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(sel_box), fill_seg, FALSE, FALSE, 0);

  /* Stroke row */
  GtkWidget *st_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget *slbl = gtk_label_new("Stroke");
  gtk_widget_set_size_request(slbl, 44, -1);
  gtk_label_set_xalign(GTK_LABEL(slbl), 0);
  gtk_box_pack_start(GTK_BOX(st_row), slbl, FALSE, FALSE, 0);
  GtkWidget *ssw = gtk_drawing_area_new();
  gtk_widget_set_size_request(ssw, 18, 18);
  g_signal_connect(ssw, "draw", G_CALLBACK(draw_swatch), insp);
  gtk_box_pack_start(GTK_BOX(st_row), ssw, FALSE, FALSE, 0);
  GtkWidget *se = gtk_entry_new();
  gtk_widget_set_name(se, "prop-stroke");
  atk_object_set_name(gtk_widget_get_accessible(se), "Property Stroke");
  gtk_entry_set_width_chars(GTK_ENTRY(se), 8);
  gtk_style_context_add_class(gtk_widget_get_style_context(se),
                              "quiet-insp-entry");
  wire_field_entry(insp, PROP_STROKE, se, NULL, FALSE);
  gtk_box_pack_start(GTK_BOX(st_row), se, TRUE, TRUE, 0);

  GtkWidget *we = gtk_entry_new();
  gtk_widget_set_name(we, "prop-width");
  atk_object_set_name(gtk_widget_get_accessible(we), "Property Stroke width");
  gtk_entry_set_width_chars(GTK_ENTRY(we), 3);
  gtk_widget_set_tooltip_text(we, "Stroke width (px)");
  gtk_style_context_add_class(gtk_widget_get_style_context(we),
                              "quiet-insp-entry");
  wire_field_entry(insp, PROP_WIDTH, we, NULL, TRUE);
  gtk_box_pack_start(GTK_BOX(st_row), we, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(sel_box), st_row, FALSE, FALSE, 0);

  GtkWidget *w_seg = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_box_set_homogeneous(GTK_BOX(w_seg), TRUE);
  gtk_style_context_add_class(gtk_widget_get_style_context(w_seg), "quiet-seg");
  const int widths[3] = {1, 2, 4};
  for (int i = 0; i < 3; i++) {
    char *wl = g_strdup_printf("%d px", widths[i]);
    GtkWidget *wb = make_seg_btn(wl, wl, G_CALLBACK(on_width_btn_clicked), insp);
    g_free(wl);
    g_object_set_data(G_OBJECT(wb), "width", GINT_TO_POINTER(widths[i]));
    gtk_box_pack_start(GTK_BOX(w_seg), wb, TRUE, TRUE, 0);
    insp->width_btns[i] = wb;
  }
  gtk_box_pack_start(GTK_BOX(sel_box), w_seg, FALSE, FALSE, 0);

  GtkWidget *d_seg = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_box_set_homogeneous(GTK_BOX(d_seg), TRUE);
  gtk_style_context_add_class(gtk_widget_get_style_context(d_seg), "quiet-seg");
  insp->dash_btns[0] =
      make_seg_btn("Solid", "Solid", G_CALLBACK(on_dash_btn_clicked), insp);
  g_object_set_data(G_OBJECT(insp->dash_btns[0]), "dashed", GINT_TO_POINTER(0));
  insp->dash_btns[1] =
      make_seg_btn("Dashed", "Dashed", G_CALLBACK(on_dash_btn_clicked), insp);
  g_object_set_data(G_OBJECT(insp->dash_btns[1]), "dashed", GINT_TO_POINTER(1));
  gtk_box_pack_start(GTK_BOX(d_seg), insp->dash_btns[0], TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(d_seg), insp->dash_btns[1], TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(sel_box), d_seg, FALSE, FALSE, 0);

  GtkWidget *paint_note = gtk_label_new("");
  gtk_label_set_xalign(GTK_LABEL(paint_note), 0);
  gtk_style_context_add_class(gtk_widget_get_style_context(paint_note),
                              "quiet-insp-muted");
  gtk_box_pack_start(GTK_BOX(sel_box), paint_note, FALSE, FALSE, 0);

  GtkWidget *paint_btn = gtk_button_new_with_label("Shape and paint…");
  gtk_style_context_add_class(gtk_widget_get_style_context(paint_btn),
                              "quiet-insp-btn");
  atk_object_set_name(gtk_widget_get_accessible(paint_btn), "Shape and paint");
  g_object_set_data(G_OBJECT(paint_btn), "action", "visual");
  g_signal_connect(paint_btn, "clicked", G_CALLBACK(on_action_btn), insp);
  gtk_box_pack_start(GTK_BOX(sel_box), paint_btn, FALSE, FALSE, 0);

  /* Typography */
  GtkWidget *typo_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_box_pack_start(GTK_BOX(typo_box),
                     gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE,
                     FALSE, 2);
  gtk_box_pack_start(GTK_BOX(typo_box), make_sec_label("Typography"), FALSE,
                     FALSE, 0);

  GtkWidget *font_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget *font_e = gtk_entry_new();
  gtk_widget_set_name(font_e, "prop-font");
  atk_object_set_name(gtk_widget_get_accessible(font_e), "Property Font");
  gtk_entry_set_width_chars(GTK_ENTRY(font_e), 12);
  gtk_style_context_add_class(gtk_widget_get_style_context(font_e),
                              "quiet-insp-entry");
  wire_field_entry(insp, PROP_FONT, font_e, NULL, FALSE);
  gtk_box_pack_start(GTK_BOX(font_row), font_e, TRUE, TRUE, 0);

  GtkWidget *size_e = gtk_entry_new();
  gtk_widget_set_name(size_e, "prop-font-size");
  atk_object_set_name(gtk_widget_get_accessible(size_e),
                      "Property Font size");
  gtk_entry_set_width_chars(GTK_ENTRY(size_e), 4);
  gtk_widget_set_tooltip_text(size_e, "Font size (pt)");
  gtk_style_context_add_class(gtk_widget_get_style_context(size_e),
                              "quiet-insp-entry");
  wire_field_entry(insp, PROP_FONT_SIZE, size_e, NULL, TRUE);
  gtk_box_pack_start(GTK_BOX(font_row), size_e, FALSE, FALSE, 0);
  GtkWidget *pt_lbl = gtk_label_new("pt");
  gtk_style_context_add_class(gtk_widget_get_style_context(pt_lbl),
                              "quiet-insp-muted");
  gtk_box_pack_start(GTK_BOX(font_row), pt_lbl, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(typo_box), font_row, FALSE, FALSE, 0);

  GtkWidget *wgt_seg = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_box_set_homogeneous(GTK_BOX(wgt_seg), TRUE);
  gtk_style_context_add_class(gtk_widget_get_style_context(wgt_seg),
                              "quiet-seg");
  insp->bold_btns[0] =
      make_seg_btn("Normal", "Weight Normal", G_CALLBACK(on_bold_btn_clicked),
                   insp);
  g_object_set_data(G_OBJECT(insp->bold_btns[0]), "bold", GINT_TO_POINTER(0));
  insp->bold_btns[1] =
      make_seg_btn("Bold", "Weight Bold", G_CALLBACK(on_bold_btn_clicked), insp);
  g_object_set_data(G_OBJECT(insp->bold_btns[1]), "bold", GINT_TO_POINTER(1));
  gtk_box_pack_start(GTK_BOX(wgt_seg), insp->bold_btns[0], TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(wgt_seg), insp->bold_btns[1], TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(typo_box), wgt_seg, FALSE, FALSE, 0);

  GtkWidget *al_seg = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_box_set_homogeneous(GTK_BOX(al_seg), TRUE);
  gtk_style_context_add_class(gtk_widget_get_style_context(al_seg),
                              "quiet-seg");
  const char *al_lbls[3] = {"Left", "Center", "Right"};
  const char *al_ids[3] = {"left", "center", "right"};
  for (int i = 0; i < 3; i++) {
    GtkWidget *ab = make_seg_btn(al_lbls[i], al_lbls[i],
                                 G_CALLBACK(on_align_btn_clicked), insp);
    g_object_set_data(G_OBJECT(ab), "align", (gpointer)al_ids[i]);
    gtk_box_pack_start(GTK_BOX(al_seg), ab, TRUE, TRUE, 0);
    insp->align_btns[i] = ab;
  }
  gtk_box_pack_start(GTK_BOX(typo_box), al_seg, FALSE, FALSE, 0);

  GtkWidget *typo_btn = gtk_button_new_with_label("Text and fill…");
  gtk_style_context_add_class(gtk_widget_get_style_context(typo_btn),
                              "quiet-insp-btn");
  atk_object_set_name(gtk_widget_get_accessible(typo_btn), "Text and fill");
  g_object_set_data(G_OBJECT(typo_btn), "action", "typography");
  g_signal_connect(typo_btn, "clicked", G_CALLBACK(on_action_btn), insp);
  gtk_box_pack_start(GTK_BOX(typo_box), typo_btn, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(sel_box), typo_box, FALSE, FALSE, 0);

  /* Connector state */
  GtkWidget *conn_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_box_pack_start(GTK_BOX(conn_box),
                     gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE,
                     FALSE, 2);
  gtk_box_pack_start(GTK_BOX(conn_box), make_sec_label("Connector"), FALSE,
                     FALSE, 0);

  GtkWidget *fr_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget *fr_l = gtk_label_new("From");
  gtk_style_context_add_class(gtk_widget_get_style_context(fr_l),
                              "quiet-insp-muted");
  gtk_box_pack_start(GTK_BOX(fr_row), fr_l, FALSE, FALSE, 0);
  GtkWidget *from_val = gtk_label_new("Unattached");
  gtk_label_set_xalign(GTK_LABEL(from_val), 1);
  gtk_label_set_ellipsize(GTK_LABEL(from_val), PANGO_ELLIPSIZE_END);
  gtk_box_pack_end(GTK_BOX(fr_row), from_val, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(conn_box), fr_row, FALSE, FALSE, 0);

  GtkWidget *to_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget *to_l = gtk_label_new("To");
  gtk_style_context_add_class(gtk_widget_get_style_context(to_l),
                              "quiet-insp-muted");
  gtk_box_pack_start(GTK_BOX(to_row), to_l, FALSE, FALSE, 0);
  GtkWidget *to_val = gtk_label_new("Unattached");
  gtk_label_set_xalign(GTK_LABEL(to_val), 1);
  gtk_label_set_ellipsize(GTK_LABEL(to_val), PANGO_ELLIPSIZE_END);
  gtk_box_pack_end(GTK_BOX(to_row), to_val, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(conn_box), to_row, FALSE, FALSE, 0);

  GtkWidget *rt_seg = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_box_set_homogeneous(GTK_BOX(rt_seg), TRUE);
  gtk_style_context_add_class(gtk_widget_get_style_context(rt_seg), "quiet-seg");
  insp->route_btns[0] =
      make_seg_btn("Straight", "Straight routing",
                   G_CALLBACK(on_route_btn_clicked), insp);
  g_object_set_data(G_OBJECT(insp->route_btns[0]), "elbow", GINT_TO_POINTER(0));
  insp->route_btns[1] =
      make_seg_btn("Elbow", "Elbow routing", G_CALLBACK(on_route_btn_clicked),
                   insp);
  g_object_set_data(G_OBJECT(insp->route_btns[1]), "elbow", GINT_TO_POINTER(1));
  gtk_box_pack_start(GTK_BOX(rt_seg), insp->route_btns[0], TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(rt_seg), insp->route_btns[1], TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(conn_box), rt_seg, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(sel_box), conn_box, FALSE, FALSE, 0);

  /* Frame state */
  GtkWidget *frame_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_box_pack_start(GTK_BOX(frame_box),
                     gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE,
                     FALSE, 2);
  gtk_box_pack_start(GTK_BOX(frame_box), make_sec_label("Screen frame"), FALSE,
                     FALSE, 0);

  GtkWidget *pr_seg = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_box_set_homogeneous(GTK_BOX(pr_seg), TRUE);
  gtk_style_context_add_class(gtk_widget_get_style_context(pr_seg), "quiet-seg");
  GtkWidget *ph_btn =
      make_seg_btn("390×844", "Phone size 390x844",
                   G_CALLBACK(on_frame_preset_clicked), insp);
  g_object_set_data(G_OBJECT(ph_btn), "pw", GINT_TO_POINTER(390));
  g_object_set_data(G_OBJECT(ph_btn), "ph", GINT_TO_POINTER(844));
  GtkWidget *dk_btn =
      make_seg_btn("1440×900", "Desktop size 1440x900",
                   G_CALLBACK(on_frame_preset_clicked), insp);
  g_object_set_data(G_OBJECT(dk_btn), "pw", GINT_TO_POINTER(1440));
  g_object_set_data(G_OBJECT(dk_btn), "ph", GINT_TO_POINTER(900));
  gtk_box_pack_start(GTK_BOX(pr_seg), ph_btn, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(pr_seg), dk_btn, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(frame_box), pr_seg, FALSE, FALSE, 0);

  GtkWidget *fstart_btn = gtk_button_new_with_label("Make starting screen");
  gtk_style_context_add_class(gtk_widget_get_style_context(fstart_btn),
                              "quiet-insp-btn");
  atk_object_set_name(gtk_widget_get_accessible(fstart_btn),
                      "Inspector Make starting screen");
  g_signal_connect(fstart_btn, "clicked", G_CALLBACK(on_frame_start_clicked),
                   insp);
  gtk_box_pack_start(GTK_BOX(frame_box), fstart_btn, FALSE, FALSE, 0);

  GtkWidget *fmenu_btn = gtk_menu_button_new();
  gtk_button_set_label(GTK_BUTTON(fmenu_btn), "Screen actions…");
  gtk_style_context_add_class(gtk_widget_get_style_context(fmenu_btn),
                              "quiet-insp-btn");
  GtkWidget *fpop = gtk_popover_new(fmenu_btn);
  GtkWidget *fbox = frame_ui_build_menu_box(insp->app, fpop);
  gtk_container_add(GTK_CONTAINER(fpop), fbox);
  gtk_widget_show_all(fbox);
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(fmenu_btn), fpop);
  gtk_box_pack_start(GTK_BOX(frame_box), fmenu_btn, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(sel_box), frame_box, FALSE, FALSE, 0);

  /* Interaction state */
  GtkWidget *inter_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_box_pack_start(GTK_BOX(inter_box),
                     gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE,
                     FALSE, 2);
  gtk_box_pack_start(GTK_BOX(inter_box), make_sec_label("Interaction"), FALSE,
                     FALSE, 0);

  GtkWidget *in_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget *in_l = gtk_label_new("On click");
  gtk_style_context_add_class(gtk_widget_get_style_context(in_l),
                              "quiet-insp-muted");
  gtk_box_pack_start(GTK_BOX(in_row), in_l, FALSE, FALSE, 0);
  GtkWidget *in_val = gtk_label_new("No interaction");
  gtk_label_set_xalign(GTK_LABEL(in_val), 1);
  gtk_label_set_ellipsize(GTK_LABEL(in_val), PANGO_ELLIPSIZE_END);
  gtk_box_pack_end(GTK_BOX(in_row), in_val, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(inter_box), in_row, FALSE, FALSE, 0);

  GtkWidget *inter_btn = gtk_button_new_with_label("Edit interaction…");
  gtk_style_context_add_class(gtk_widget_get_style_context(inter_btn),
                              "quiet-insp-btn");
  atk_object_set_name(gtk_widget_get_accessible(inter_btn),
                      "Edit interaction");
  g_signal_connect(inter_btn, "clicked", G_CALLBACK(on_inter_clicked), insp);
  gtk_box_pack_start(GTK_BOX(inter_box), inter_btn, FALSE, FALSE, 0);

  GtkWidget *inter_hint = gtk_label_new("Move into a screen to connect.");
  gtk_label_set_xalign(GTK_LABEL(inter_hint), 0);
  gtk_label_set_line_wrap(GTK_LABEL(inter_hint), TRUE);
  gtk_style_context_add_class(gtk_widget_get_style_context(inter_hint),
                              "quiet-insp-muted");
  gtk_box_pack_start(GTK_BOX(inter_box), inter_hint, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(sel_box), inter_box, FALSE, FALSE, 0);

  gtk_box_pack_start(GTK_BOX(content), sel_box, FALSE, FALSE, 0);

  gtk_container_add(GTK_CONTAINER(scroll), content);
  gtk_box_pack_start(GTK_BOX(insp->panel), scroll, TRUE, TRUE, 0);

  insp->scroll = scroll;
  insp->content = content;
  insp->error_label = err;
  insp->summary = summary;
  insp->subtitle = sub;
  insp->label_row = label_row;
  insp->empty_box = empty_box;
  insp->grid_check = grid_chk;
  insp->snap_check = snap_chk;
  insp->sel_box = sel_box;
  insp->geo_note = geo_note;
  insp->fill_swatch = fsw;
  insp->stroke_swatch = ssw;
  insp->paint_note = paint_note;
  insp->paint_btn = paint_btn;
  insp->typo_box = typo_box;
  insp->typo_btn = typo_btn;
  insp->conn_box = conn_box;
  insp->from_val = from_val;
  insp->to_val = to_val;
  insp->frame_box = frame_box;
  insp->frame_phone_btn = ph_btn;
  insp->frame_desk_btn = dk_btn;
  insp->frame_start_btn = fstart_btn;
  insp->frame_menu_btn = fmenu_btn;
  insp->frame_popover = fpop;
  insp->inter_box = inter_box;
  insp->inter_val = in_val;
  insp->inter_btn = inter_btn;
  insp->inter_hint = inter_hint;

  gtk_widget_show_all(scroll);
  gtk_widget_set_sensitive(insp->content, insp->sensitive);
}

GtkWidget *ui_inspector_create(App *a, const UiHooks *hooks) {
  if (!a)
    return NULL;
  UiInspector *insp = g_new0(UiInspector, 1);
  insp->app = a;
  if (hooks)
    insp->hooks = *hooks;
  insp->sensitive = TRUE;
  insp->pending_id = -1;

  GtkWidget *panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_name(panel, "properties-drawer");
  gtk_style_context_add_class(gtk_widget_get_style_context(panel),
                              "quiet-drawer");
  gtk_style_context_add_class(gtk_widget_get_style_context(panel), "right");
  gtk_widget_set_size_request(panel, 264, -1);

  GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_style_context_add_class(gtk_widget_get_style_context(head),
                              "quiet-drawer-head");
  GtkWidget *title = gtk_label_new("Properties");
  gtk_label_set_xalign(GTK_LABEL(title), 0);
  gtk_style_context_add_class(gtk_widget_get_style_context(title),
                              "quiet-drawer-title");
  gtk_box_pack_start(GTK_BOX(head), title, TRUE, TRUE, 0);

  GtkWidget *close_btn = gtk_button_new_with_label("×");
  gtk_widget_set_tooltip_text(close_btn, "Close Properties (F3)");
  atk_object_set_name(gtk_widget_get_accessible(close_btn), "Close Properties");
  gtk_style_context_add_class(gtk_widget_get_style_context(close_btn),
                              "quiet-close");
  g_signal_connect(close_btn, "clicked", G_CALLBACK(on_close_clicked), insp);
  gtk_box_pack_end(GTK_BOX(head), close_btn, FALSE, FALSE, 0);

  gtk_box_pack_start(GTK_BOX(panel), head, FALSE, FALSE, 0);
  gtk_widget_show_all(head);
  gtk_widget_set_no_show_all(panel, TRUE);
  gtk_widget_hide(panel);

  insp->panel = panel;
  insp->header = head;
  insp->close_btn = close_btn;
  a->inspector = insp;
  return panel;
}

static void detach_inspector_signals(GtkWidget *w, gpointer insp) {
  if (!w)
    return;
  g_signal_handlers_disconnect_by_data(w, insp);
  g_object_set_data(G_OBJECT(w), "insp", NULL);
  if (GTK_IS_CONTAINER(w)) {
    GList *ch = gtk_container_get_children(GTK_CONTAINER(w));
    for (GList *l = ch; l; l = l->next)
      detach_inspector_signals(l->data, insp);
    g_list_free(ch);
  }
}

void ui_inspector_free(App *a) {
  if (!a || !a->inspector)
    return;
  UiInspector *insp = a->inspector;
  insp->cancelling = TRUE;
  if (insp->frame_popover)
    gtk_popover_popdown(GTK_POPOVER(insp->frame_popover));
  if (insp->panel)
    detach_inspector_signals(insp->panel, insp);
  for (int i = 0; i < PROP_COUNT; i++) {
    g_free(insp->fields[i].clean_text);
    insp->fields[i].entry = NULL;
    insp->fields[i].box_wrap = NULL;
  }
  g_free(insp->synced_doc_id);
  g_clear_pointer(&insp->synced_ids, g_ptr_array_unref);
  g_clear_pointer(&insp->synced_revs, g_hash_table_unref);
  g_clear_pointer(&insp->pending_revs, g_hash_table_unref);
  g_free(insp->fill_preview);
  g_free(insp->stroke_preview);
  a->appearance = NULL;
  g_free(insp);
  a->inspector = NULL;
}

GtkWidget *ui_inspector_panel(App *a) {
  return a && a->inspector ? a->inspector->panel : NULL;
}

gboolean ui_inspector_is_built(App *a) {
  return a && a->inspector ? a->inspector->built : FALSE;
}

void ui_inspector_set_visible(App *a, gboolean visible, int drawer_width) {
  if (!a || !a->inspector || !a->inspector->panel)
    return;
  UiInspector *insp = a->inspector;
  if (!visible && insp->frame_popover)
    gtk_popover_popdown(GTK_POPOVER(insp->frame_popover));
  if (visible) {
    ensure_built(insp);
    insp->force_reload = TRUE;
  }
  if (drawer_width > 0)
    gtk_widget_set_size_request(insp->panel, drawer_width, -1);
  gtk_widget_set_visible(insp->panel, visible);
  if (visible)
    ui_inspector_refresh(a);
}

static void capture_selection_snapshot(UiInspector *insp, Doc *doc,
                                       GHashTable *sel) {
  g_free(insp->synced_doc_id);
  insp->synced_doc_id = g_strdup(doc->id ? doc->id : "");
  insp->synced_doc_gen = doc->generation;
  insp->synced_doc_rev = doc->rev;

  if (!insp->synced_ids)
    insp->synced_ids = g_ptr_array_new_with_free_func(g_free);
  else
    g_ptr_array_set_size(insp->synced_ids, 0);

  if (!insp->synced_revs)
    insp->synced_revs =
        g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
  else
    g_hash_table_remove_all(insp->synced_revs);

  GHashTableIter it;
  gpointer id;
  g_hash_table_iter_init(&it, sel);
  while (g_hash_table_iter_next(&it, &id, NULL)) {
    Shape *s = doc_find(doc, id);
    if (!s)
      continue;
    g_ptr_array_add(insp->synced_ids, g_strdup(id));
    guint64 *rev = g_new(guint64, 1);
    *rev = s->rev;
    g_hash_table_insert(insp->synced_revs, g_strdup(id), rev);
  }
}

void ui_inspector_refresh(App *a) {
  if (!a || !a->inspector || !a->doc)
    return;
  UiInspector *insp = a->inspector;
  if (!insp->built || !gtk_widget_get_visible(insp->panel) || insp->cancelling)
    return;

  gboolean live_allowed =
      insp->sensitive && !a->playing && !a->dragging &&
      (!a->locked || g_hash_table_size(a->locked) == 0);
  if (insp->content)
    gtk_widget_set_sensitive(insp->content, live_allowed);

  gboolean doc_changed =
      insp->synced_doc_gen != a->doc->generation ||
      g_strcmp0(insp->synced_doc_id, a->doc->id ? a->doc->id : "") != 0;
  gboolean sel_changed = !selection_matches(insp, a->selection);

  if (doc_changed || sel_changed) {
    clear_pending_edit(
        insp,
        doc_changed ? "Pending property edit cancelled (document changed)"
                    : "Pending property edit cancelled (selection changed)",
        TRUE);
    set_error(insp, NULL, NULL);
    insp->force_reload = TRUE;
  } else if (!insp->force_reload && insp->synced_doc_rev == a->doc->rev) {
    /* Fast no-op when document rev and selection are unchanged. */
    if (!insp->synced_ids || !insp->synced_ids->len) {
      insp->syncing = TRUE;
      if (insp->grid_check)
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(insp->grid_check),
                                     a->grid);
      if (insp->snap_check)
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(insp->snap_check),
                                     a->snap);
      insp->syncing = FALSE;
    }
    return;
  }

  capture_selection_snapshot(insp, a->doc, a->selection);
  insp->force_reload = FALSE;

  insp->syncing = TRUE;
  guint count = insp->synced_ids ? insp->synced_ids->len : 0;

  if (count == 0) {
    gtk_label_set_text(GTK_LABEL(insp->summary), "No selection");
    gtk_label_set_text(
        GTK_LABEL(insp->subtitle),
        "Select objects on the canvas to edit style and geometry.");
    gtk_widget_set_visible(insp->label_row, FALSE);
    gtk_widget_set_visible(insp->empty_box, TRUE);
    gtk_widget_set_visible(insp->sel_box, FALSE);
    for (int i = 0; i < PROP_COUNT; i++)
      set_field_state(insp, (PropId)i, "", FALSE, 0, FALSE, FALSE, FALSE);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(insp->grid_check), a->grid);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(insp->snap_check), a->snap);
    insp->syncing = FALSE;
    return;
  }

  gtk_widget_set_visible(insp->empty_box, FALSE);
  gtk_widget_set_visible(insp->sel_box, TRUE);
  gtk_widget_set_visible(insp->label_row, TRUE);

  if (count == 1) {
    Shape *s = doc_find(a->doc, insp->synced_ids->pdata[0]);
    if (!s) {
      insp->syncing = FALSE;
      return;
    }
    gtk_label_set_text(GTK_LABEL(insp->summary),
                       *s->label ? s->label : pretty_type(s->type));
    Shape *scr = *s->screen ? doc_find(a->doc, s->screen) : NULL;
    char *sub = g_strdup_printf(
        "%s · %s",
        scr ? (*scr->label ? scr->label : scr->id)
            : (shape_is_frame(s) ? "Screen" : "Outside screens"),
        pretty_type(s->type));
    gtk_label_set_text(GTK_LABEL(insp->subtitle), sub);
    g_free(sub);

    set_field_state(insp, PROP_LABEL, s->label, FALSE, 0, FALSE, TRUE, TRUE);

    gboolean gw = shape_geo_writable(s);
    double gx = s->x, gy = s->y, gwid = s->w, gh = s->h;
    if (shape_is_connector(s) && (*s->from || *s->to)) {
      Point pa, pb;
      shape_endpoints(a->doc, s, &pa, &pb);
      gx = MIN(pa.x, pb.x);
      gy = MIN(pa.y, pb.y);
      gwid = fabs(pb.x - pa.x);
      gh = fabs(pb.y - pa.y);
    }
    char bx[32], by[32], bw[32], bh[32], br[32], bo[32], bp[32], bfs[32];
    fmt_num(gx, bx, sizeof(bx));
    fmt_num(gy, by, sizeof(by));
    fmt_num(gwid, bw, sizeof(bw));
    fmt_num(gh, bh, sizeof(bh));
    set_field_state(insp, PROP_X, bx, TRUE, gx, FALSE, gw, gw);
    set_field_state(insp, PROP_Y, by, TRUE, gy, FALSE, gw, gw);
    set_field_state(insp, PROP_W, bw, TRUE, gwid, FALSE, gw, gw);
    set_field_state(insp, PROP_H, bh, TRUE, gh, FALSE, gw, gw);

    if (gw) {
      gtk_widget_set_visible(insp->geo_note, FALSE);
    } else {
      gtk_label_set_text(
          GTK_LABEL(insp->geo_note),
          shape_is_connector(s)
              ? ((*s->from || *s->to)
                     ? "Attached endpoints: bounds are read-only."
                     : "Line/arrow bounds are read-only.")
              : "Bounds are read-only for freehand and icon shapes.");
      gtk_widget_set_visible(insp->geo_note, TRUE);
    }

    gboolean hr = shape_has_radius(s);
    double rval =
        hr ? visual_radius(s->visual, !strcmp(s->type, "rounded") ? 16 : 0) : 0;
    fmt_num(rval, br, sizeof(br));
    set_field_state(insp, PROP_RADIUS, hr ? br : "", hr, rval, FALSE, hr, hr);

    gboolean ho = shape_has_fill_opacity(s);
    double oval = s->fill_opacity * 100.0;
    fmt_num(oval, bo, sizeof(bo));
    set_field_state(insp, PROP_OPACITY, ho ? bo : "", ho, oval, FALSE, ho, ho);

    set_field_state(insp, PROP_STROKE, s->stroke, FALSE, 0, FALSE, TRUE, TRUE);
    set_field_state(insp, PROP_FILL, s->fill, FALSE, 0, FALSE, TRUE, TRUE);
    fmt_num(s->width, bp, sizeof(bp));
    set_field_state(insp, PROP_WIDTH, bp, TRUE, s->width, FALSE, TRUE, TRUE);

    g_free(insp->stroke_preview);
    insp->stroke_preview = g_strdup(s->stroke);
    insp->stroke_mixed_preview = FALSE;
    g_free(insp->fill_preview);
    insp->fill_preview = g_strdup(s->fill);
    insp->fill_mixed_preview = FALSE;
    insp->fill_grad_preview = visual_has_gradient(s->visual);
    gtk_widget_queue_draw(insp->fill_swatch);
    gtk_widget_queue_draw(insp->stroke_swatch);

    for (int i = 0; i < 5; i++)
      set_active_class(insp->swatch_btns[i],
                       !strcmp(s->stroke, insp_palette[i]));
    set_active_class(insp->fill_none_btn, !strcmp(s->fill, "none"));
    set_active_class(insp->fill_tint_btn, strcmp(s->fill, "none") != 0);
    const int widths[3] = {1, 2, 4};
    for (int i = 0; i < 3; i++)
      set_active_class(insp->width_btns[i], fabs(s->width - widths[i]) < 1e-6);
    set_active_class(insp->dash_btns[0], !s->dashed);
    set_active_class(insp->dash_btns[1], s->dashed);

    if (visual_has_gradient(s->visual)) {
      gtk_label_set_text(GTK_LABEL(insp->paint_note),
                         "Linear gradient active (edit stops in Shape and paint…)");
      gtk_widget_set_visible(insp->paint_note, TRUE);
    } else if (!strcmp(s->type, "vector")) {
      gtk_label_set_text(GTK_LABEL(insp->paint_note),
                         "SVG icon recolor/original available in Shape and paint…");
      gtk_widget_set_visible(insp->paint_note, TRUE);
    } else {
      gtk_widget_set_visible(insp->paint_note, FALSE);
    }

    gboolean ht = shape_has_typography(s);
    gtk_widget_set_visible(insp->typo_box, ht);
    if (ht) {
      set_field_state(insp, PROP_FONT, s->font, FALSE, 0, FALSE, TRUE, TRUE);
      fmt_num(s->font_size, bfs, sizeof(bfs));
      set_field_state(insp, PROP_FONT_SIZE, bfs, TRUE, s->font_size, FALSE,
                      TRUE, TRUE);
      set_active_class(insp->bold_btns[0], !s->bold);
      set_active_class(insp->bold_btns[1], s->bold);
      const char *al_ids[3] = {"left", "center", "right"};
      for (int i = 0; i < 3; i++)
        set_active_class(insp->align_btns[i], !strcmp(s->align, al_ids[i]));
    }

    gboolean is_conn = shape_is_connector(s);
    gtk_widget_set_visible(insp->conn_box, is_conn);
    if (is_conn) {
      Shape *f_end = *s->from ? doc_find(a->doc, s->from) : NULL;
      Shape *t_end = *s->to ? doc_find(a->doc, s->to) : NULL;
      gtk_label_set_text(
          GTK_LABEL(insp->from_val),
          f_end ? (*f_end->label ? f_end->label : f_end->id)
                : (*s->from ? s->from : "Unattached"));
      gtk_label_set_text(
          GTK_LABEL(insp->to_val),
          t_end ? (*t_end->label ? t_end->label : t_end->id)
                : (*s->to ? s->to : "Unattached"));
      set_active_class(insp->route_btns[0], !s->elbow);
      set_active_class(insp->route_btns[1], s->elbow);
    }

    gboolean is_fr = shape_is_frame(s);
    gtk_widget_set_visible(insp->frame_box, is_fr);
    if (is_fr) {
      gtk_button_set_label(
          GTK_BUTTON(insp->frame_start_btn),
          s->prototype_start ? "Starting screen ✓" : "Make starting screen");
      gtk_widget_set_sensitive(insp->frame_start_btn, !s->prototype_start);
      set_active_class(insp->frame_phone_btn,
                       fabs(s->w - 390) < 1e-6 && fabs(s->h - 844) < 1e-6);
      set_active_class(insp->frame_desk_btn,
                       fabs(s->w - 1440) < 1e-6 && fabs(s->h - 900) < 1e-6);
    }

    gtk_widget_set_visible(insp->inter_box, !is_fr);
    if (!is_fr) {
      gboolean in_screen = *s->screen != '\0';
      if (!in_screen) {
        gtk_label_set_text(GTK_LABEL(insp->inter_val), "Outside screens");
      } else if (!strcmp(s->action, "back")) {
        gtk_label_set_text(GTK_LABEL(insp->inter_val), "Go back");
      } else if (!strcmp(s->action, "navigate") && *s->target) {
        Shape *tgt = doc_find(a->doc, s->target);
        gtk_label_set_text(
            GTK_LABEL(insp->inter_val),
            tgt ? (*tgt->label ? tgt->label : tgt->id) : s->target);
      } else {
        gtk_label_set_text(GTK_LABEL(insp->inter_val), "No interaction");
      }
      gtk_widget_set_sensitive(insp->inter_btn, in_screen);
      gtk_widget_set_visible(insp->inter_hint, !in_screen);
    }

    insp->syncing = FALSE;
    return;
  }

  /* Multiple selection (count >= 2): O(selection_size) with early mixed exit. */
  char *title = g_strdup_printf("%u objects selected", count);
  gtk_label_set_text(GTK_LABEL(insp->summary), title);
  g_free(title);

  Shape *first = doc_find(a->doc, insp->synced_ids->pdata[0]);
  gboolean same_type = first != NULL;
  gboolean same_label = first != NULL;
  gboolean all_radius = first && shape_has_radius(first);
  gboolean same_radius = all_radius;
  double r0 = all_radius
                  ? visual_radius(first->visual,
                                  !strcmp(first->type, "rounded") ? 16 : 0)
                  : 0;
  gboolean any_op = first && shape_has_fill_opacity(first);
  gboolean same_op = any_op;
  double o0 = first ? first->fill_opacity : 0;
  gboolean same_stroke = first != NULL, same_fill = first != NULL,
           same_width = first != NULL, same_dash = first != NULL,
           same_grad = first != NULL;
  gboolean any_typo = first && shape_has_typography(first);
  gboolean same_font = any_typo, same_fsize = any_typo, same_bold = any_typo,
           same_align = any_typo;
  gboolean all_conn = first && shape_is_connector(first);
  gboolean same_elbow = all_conn;
  const char *ref_font = any_typo ? first->font : NULL;
  double ref_fsize = any_typo ? first->font_size : 14;
  gboolean ref_bold = any_typo ? first->bold : FALSE;
  const char *ref_align = any_typo ? first->align : NULL;

  for (guint i = 1; i < insp->synced_ids->len; i++) {
    Shape *s = doc_find(a->doc, insp->synced_ids->pdata[i]);
    if (!s)
      continue;
    if (same_type && strcmp(s->type, first->type))
      same_type = FALSE;
    if (same_label && strcmp(s->label, first->label))
      same_label = FALSE;
    if (!shape_has_radius(s)) {
      all_radius = FALSE;
      same_radius = FALSE;
    } else if (same_radius) {
      double rv =
          visual_radius(s->visual, !strcmp(s->type, "rounded") ? 16 : 0);
      if (fabs(rv - r0) > 1e-6)
        same_radius = FALSE;
    }
    if (shape_has_fill_opacity(s)) {
      if (!any_op) {
        any_op = TRUE;
        o0 = s->fill_opacity;
        same_op = TRUE;
      } else if (same_op && fabs(s->fill_opacity - o0) > 1e-6) {
        same_op = FALSE;
      }
    }
    if (same_stroke && strcmp(s->stroke, first->stroke))
      same_stroke = FALSE;
    if (same_fill && strcmp(s->fill, first->fill))
      same_fill = FALSE;
    if (same_grad && visual_has_gradient(s->visual) != visual_has_gradient(first->visual))
      same_grad = FALSE;
    if (same_width && fabs(s->width - first->width) > 1e-6)
      same_width = FALSE;
    if (same_dash && s->dashed != first->dashed)
      same_dash = FALSE;
    if (shape_has_typography(s)) {
      if (!any_typo) {
        any_typo = TRUE;
        same_font = same_fsize = same_bold = same_align = TRUE;
        ref_font = s->font;
        ref_fsize = s->font_size;
        ref_bold = s->bold;
        ref_align = s->align;
      } else {
        if (same_font && strcmp(s->font, ref_font))
          same_font = FALSE;
        if (same_fsize && fabs(s->font_size - ref_fsize) > 1e-6)
          same_fsize = FALSE;
        if (same_bold && s->bold != ref_bold)
          same_bold = FALSE;
        if (same_align && strcmp(s->align, ref_align))
          same_align = FALSE;
      }
    }
    if (!shape_is_connector(s)) {
      all_conn = FALSE;
      same_elbow = FALSE;
    } else if (same_elbow && s->elbow != first->elbow) {
      same_elbow = FALSE;
    }
    if (!same_type && !same_label && !all_radius && !same_op && !same_stroke &&
        !same_fill && !same_width && !same_dash && !same_font && !same_fsize &&
        !same_bold && !same_align && !all_conn)
      break;
  }

  gtk_label_set_text(GTK_LABEL(insp->subtitle),
                     same_type ? pretty_type(first->type) : "Mixed types");
  set_field_state(insp, PROP_LABEL, same_label ? first->label : "", FALSE, 0,
                  !same_label, TRUE, TRUE);

  /* Absolute geometry is always disabled in multi-selection. */
  set_field_state(insp, PROP_X, "", FALSE, 0, TRUE, FALSE, FALSE);
  set_field_state(insp, PROP_Y, "", FALSE, 0, TRUE, FALSE, FALSE);
  set_field_state(insp, PROP_W, "", FALSE, 0, TRUE, FALSE, FALSE);
  set_field_state(insp, PROP_H, "", FALSE, 0, TRUE, FALSE, FALSE);
  gtk_label_set_text(insp->geo_note ? GTK_LABEL(insp->geo_note) : NULL,
                     "Absolute geometry disabled for multiple selection.");
  gtk_widget_set_visible(insp->geo_note, TRUE);

  char buf[32];
  if (all_radius && same_radius) {
    fmt_num(r0, buf, sizeof(buf));
    set_field_state(insp, PROP_RADIUS, buf, TRUE, r0, FALSE, TRUE, TRUE);
  } else {
    set_field_state(insp, PROP_RADIUS, "", FALSE, 0, all_radius, all_radius,
                    all_radius);
  }
  if (any_op && same_op) {
    fmt_num(o0 * 100.0, buf, sizeof(buf));
    set_field_state(insp, PROP_OPACITY, buf, TRUE, o0 * 100.0, FALSE, TRUE,
                    TRUE);
  } else {
    set_field_state(insp, PROP_OPACITY, "", FALSE, 0, any_op, any_op, any_op);
  }

  set_field_state(insp, PROP_STROKE, same_stroke ? first->stroke : "", FALSE, 0,
                  !same_stroke, TRUE, TRUE);
  set_field_state(insp, PROP_FILL, same_fill ? first->fill : "", FALSE, 0,
                  !same_fill, TRUE, TRUE);
  if (same_width) {
    fmt_num(first->width, buf, sizeof(buf));
    set_field_state(insp, PROP_WIDTH, buf, TRUE, first->width, FALSE, TRUE,
                    TRUE);
  } else {
    set_field_state(insp, PROP_WIDTH, "", FALSE, 0, TRUE, TRUE, TRUE);
  }

  g_free(insp->stroke_preview);
  insp->stroke_preview = same_stroke ? g_strdup(first->stroke) : NULL;
  insp->stroke_mixed_preview = !same_stroke;
  g_free(insp->fill_preview);
  insp->fill_preview = same_fill ? g_strdup(first->fill) : NULL;
  insp->fill_mixed_preview = !same_fill;
  insp->fill_grad_preview = same_grad && visual_has_gradient(first->visual);
  gtk_widget_queue_draw(insp->fill_swatch);
  gtk_widget_queue_draw(insp->stroke_swatch);

  for (int i = 0; i < 5; i++)
    set_active_class(insp->swatch_btns[i],
                     same_stroke && !strcmp(first->stroke, insp_palette[i]));
  set_active_class(insp->fill_none_btn,
                   same_fill && !strcmp(first->fill, "none"));
  set_active_class(insp->fill_tint_btn,
                   same_fill && strcmp(first->fill, "none") != 0);
  const int widths[3] = {1, 2, 4};
  for (int i = 0; i < 3; i++)
    set_active_class(insp->width_btns[i],
                     same_width && fabs(first->width - widths[i]) < 1e-6);
  set_active_class(insp->dash_btns[0], same_dash && !first->dashed);
  set_active_class(insp->dash_btns[1], same_dash && first->dashed);
  gtk_widget_set_visible(insp->paint_note, FALSE);

  gtk_widget_set_visible(insp->typo_box, any_typo);
  if (any_typo) {
    set_field_state(insp, PROP_FONT, same_font ? ref_font : "", FALSE, 0,
                    !same_font, TRUE, TRUE);
    if (same_fsize) {
      fmt_num(ref_fsize, buf, sizeof(buf));
      set_field_state(insp, PROP_FONT_SIZE, buf, TRUE, ref_fsize, FALSE, TRUE,
                      TRUE);
    } else {
      set_field_state(insp, PROP_FONT_SIZE, "", FALSE, 0, TRUE, TRUE, TRUE);
    }
    set_active_class(insp->bold_btns[0], same_bold && !ref_bold);
    set_active_class(insp->bold_btns[1], same_bold && ref_bold);
    const char *al_ids[3] = {"left", "center", "right"};
    for (int i = 0; i < 3; i++)
      set_active_class(insp->align_btns[i],
                       same_align && ref_align && !strcmp(ref_align, al_ids[i]));
  }

  gtk_widget_set_visible(insp->conn_box, all_conn);
  if (all_conn) {
    gtk_label_set_text(GTK_LABEL(insp->from_val), "Multiple connectors");
    gtk_label_set_text(GTK_LABEL(insp->to_val), "—");
    set_active_class(insp->route_btns[0], same_elbow && !first->elbow);
    set_active_class(insp->route_btns[1], same_elbow && first->elbow);
  }
  gtk_widget_set_visible(insp->frame_box, FALSE);
  gtk_widget_set_visible(insp->inter_box, FALSE);

  insp->syncing = FALSE;
}

void ui_inspector_set_sensitive(App *a, gboolean enabled) {
  if (!a || !a->inspector)
    return;
  a->inspector->sensitive = enabled;
  if (a->inspector->content)
    gtk_widget_set_sensitive(a->inspector->content, enabled);
  if (a->inspector->close_btn)
    gtk_widget_set_sensitive(a->inspector->close_btn, enabled);
}

gboolean ui_inspector_owns_widget(App *a, GtkWidget *w) {
  if (!a || !a->inspector || !a->inspector->panel || !w)
    return FALSE;
  return w == a->inspector->panel ||
         gtk_widget_is_ancestor(w, a->inspector->panel);
}

static InspField *find_focused_field(UiInspector *insp) {
  if (!insp || !insp->app || !insp->app->window)
    return NULL;
  GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(insp->app->window));
  for (int i = 0; i < PROP_COUNT; i++)
    if (insp->fields[i].entry && insp->fields[i].entry == focus)
      return &insp->fields[i];
  return NULL;
}

gboolean ui_inspector_commit_focused(App *a) {
  if (!a || !a->inspector || !a->inspector->built)
    return TRUE;
  InspField *f = find_focused_field(a->inspector);
  if (!f || !f->dirty)
    return TRUE;
  return commit_field(a->inspector, f, TRUE);
}

gboolean ui_inspector_revert_focused(App *a) {
  if (!a || !a->inspector || !a->inspector->built)
    return FALSE;
  UiInspector *insp = a->inspector;
  InspField *f = find_focused_field(insp);
  if (!f)
    return FALSE;
  if (f->dirty) {
    gboolean prev = insp->syncing;
    insp->syncing = TRUE;
    gtk_entry_set_text(GTK_ENTRY(f->entry), f->clean_text ? f->clean_text : "");
    insp->syncing = prev;
    f->dirty = FALSE;
    if (insp->pending_id == (int)f->id) {
      insp->pending_id = -1;
      insp->pending_doc_gen = 0;
      g_clear_pointer(&insp->pending_revs, g_hash_table_unref);
    }
    set_error(insp, NULL, NULL);
    return TRUE;
  }
  set_error(insp, NULL, NULL);
  return TRUE;
}

void ui_inspector_cancel_pending(App *a, const char *status_msg) {
  if (!a || !a->inspector)
    return;
  UiInspector *insp = a->inspector;
  insp->cancelling = TRUE;
  clear_pending_edit(insp, status_msg, TRUE);
  set_error(insp, NULL, NULL);
  insp->force_reload = TRUE;
  insp->cancelling = FALSE;
}

const char *ui_inspector_error_text(App *a) {
  if (!a || !a->inspector || !a->inspector->error_label ||
      !gtk_widget_get_visible(a->inspector->error_label))
    return "";
  return gtk_label_get_text(GTK_LABEL(a->inspector->error_label));
}
