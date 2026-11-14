/* Included by bridge.c: a bounded one-shot compiler, off the GTK main thread.
 */
struct NativeHtmlJob {
  Bridge *bridge;
  Client *client;
  GSubprocess *process;
  GCancellable *cancel;
  JsonNode *request;
  char *input, *output, *diagnostic, *page_id, *document;
  guint64 generation, revision;
  double x, y, width, dpi;
  guint timeout, profile;
  gboolean timed_out;
};
static void html_job_cancel(NativeHtmlJob *j) {
  if (!j)
    return;
  g_cancellable_cancel(j->cancel);
  if (j->process)
    g_subprocess_force_exit(j->process);
}
static gboolean html_timeout(gpointer data) {
  NativeHtmlJob *j = data;
  j->timeout = 0;
  j->timed_out = TRUE;
  html_job_cancel(j);
  return G_SOURCE_REMOVE;
}
static gboolean html_locked(App *a, HtmlPage *p, JsonArray *objects) {
  GHashTableIter it;
  gpointer key;
  g_hash_table_iter_init(&it, a->locked);
  while (g_hash_table_iter_next(&it, &key, NULL)) {
    if (p && g_hash_table_contains(p->members, key))
      return TRUE;
    Shape *shape = doc_find(a->doc, key);
    if (shape && p &&
        (g_hash_table_contains(p->members, shape->from) ||
         g_hash_table_contains(p->members, shape->to)))
      return TRUE;
    if (objects)
      for (guint i = 0; i < json_array_get_length(objects); i++)
        if (!strcmp(key,
                    jstr(json_array_get_object_element(objects, i), "id", "")))
          return TRUE;
  }
  return FALSE;
}
static JsonNode *html_feedback(Client *c, JsonObject *args, HtmlPage *page,
                               gboolean source, gboolean changed,
                               gboolean dry_run, GError **error) {
  App *a = c->bridge->app;
  if (!c->bridge->preview_path)
    c->bridge->preview_path =
        g_strconcat(c->bridge->path, ".preview.png", NULL);
  JsonNode *result = state_page(a, 0, 0, FALSE, FALSE);
  if (jbool(args, "include_image", FALSE)) {
    JsonNode *opts = json_object_node();
    JsonObject *options = json_node_get_object(opts);
    json_object_set_boolean_member(options, "include_image", TRUE);
    json_object_set_int_member(options, "limit", 0);
    if (page && g_hash_table_size(page->members)) {
      JsonObject *scope = json_object_new();
      json_object_set_string_member(scope, "kind", "html_page");
      json_object_set_string_member(scope, "id", page->id);
      json_object_set_object_member(options, "scope", scope);
    }
    GError *preview_error = NULL;
    JsonNode *preview = agent_inspect(a, options, result,
                                      c->bridge->preview_path, &preview_error);
    if (preview) {
      json_node_free(result);
      result = preview;
    } else {
      json_object_set_string_member(
          json_node_get_object(result), "preview_error",
          preview_error ? preview_error->message : "Preview unavailable");
      g_clear_error(&preview_error);
    }
    json_node_free(opts);
  }
  JsonObject *canvas = json_object_new();
  json_object_set_string_member(canvas, "session", c->bridge->session);
  json_object_set_string_member(canvas, "document", a->doc->id);
  json_object_set_int_member(canvas, "generation", a->doc->generation);
  json_object_set_int_member(canvas, "revision", a->doc->rev);
  json_object_set_object_member(json_node_get_object(result), "canvas", canvas);
  json_object_set_string_member(json_node_get_object(result), "editor_version",
                                LD_VERSION);
  JsonObject *o = json_node_get_object(result);
  if (page) {
    JsonNode *pn = html_page_json(page, source);
    json_object_set_int_member(json_node_get_object(pn), "object_count",
                               html_page_count(a->doc, page));
    json_object_set_member(o, "html_page", pn);
  }
  json_object_set_boolean_member(o, "changed", changed);
  json_object_set_boolean_member(o, "dry_run", dry_run);
  json_object_set_boolean_member(o, "committed", !dry_run);
  return result;
}
static JsonNode *html_page_action(Client *c, const char *tool, JsonObject *args,
                                  GError **error) {
  App *a = c->bridge->app;
  const char *id = jstr(args, "page_id", "");
  HtmlPage *page =
      a->doc->html_pages ? g_hash_table_lookup(a->doc->html_pages, id) : NULL;
  if (!page) {
    fail(error, "HTML page not found; inspect canvas page summaries");
    return NULL;
  }
  if (!strcmp(tool, "inspect_html"))
    return html_feedback(c, args, page, TRUE, FALSE, FALSE, error);
  if (strcmp(tool, "detach_html")) {
    fail(error, "HTML composition requires the asynchronous bridge");
    return NULL;
  }
  if (html_locked(a, page, NULL)) {
    fail(error, "BUSY: an HTML page object is being edited");
    return NULL;
  }
  if (!doc_apply_html(a->doc, id, NULL, NULL, jstr(args, "actor", "agent"),
                      FALSE, error))
    return NULL;
  app_reveal_editor(a, FALSE);
  app_changed(a, jstr(args, "actor", "agent"));
  app_schedule_cleanup(a);
  return html_feedback(c, args, NULL, FALSE, TRUE, FALSE, error);
}
static GByteArray *html_read(GInputStream *stream, gsize max,
                             GCancellable *cancel, GError **error) {
  GByteArray *data = g_byte_array_new();
  guint8 buffer[4096];
  for (;;) {
    gssize n =
        g_input_stream_read(stream, buffer, sizeof buffer, cancel, error);
    if (n < 0) {
      g_byte_array_unref(data);
      return NULL;
    }
    if (!n)
      break;
    if (data->len + (gsize)n > max) {
      g_byte_array_unref(data);
      fail(error, "HTML compiler output exceeds its limit");
      return NULL;
    }
    g_byte_array_append(data, buffer, n);
  }
  g_byte_array_append(data, (const guint8 *)"", 1);
  return data;
}
static void html_worker(GTask *task, gpointer unused, gpointer data,
                        GCancellable *cancel) {
  NativeHtmlJob *j = data;
  GError *error = NULL;
  gboolean ok = g_output_stream_write_all(
      g_subprocess_get_stdin_pipe(j->process), j->input, strlen(j->input), NULL,
      cancel, &error);
  if (ok)
    ok = g_output_stream_close(g_subprocess_get_stdin_pipe(j->process), cancel,
                               &error);
  GByteArray *out = ok ? html_read(g_subprocess_get_stdout_pipe(j->process),
                                   LD_MAX_REQUEST, cancel, &error)
                       : NULL;
  if (!out)
    ok = FALSE;
  GByteArray *err = ok ? html_read(g_subprocess_get_stderr_pipe(j->process),
                                   8192, cancel, &error)
                       : NULL;
  if (!err)
    ok = FALSE;
  if (!ok)
    g_subprocess_force_exit(j->process);
  g_subprocess_wait(j->process, NULL, NULL);
  if (out)
    j->output = (char *)g_byte_array_free(out, FALSE);
  if (err)
    j->diagnostic = (char *)g_byte_array_free(err, FALSE);
  if (ok && !g_subprocess_get_successful(j->process)) {
    fail(&error, "%s",
         j->diagnostic && *j->diagnostic ? j->diagnostic
                                         : "HTML compiler failed");
    ok = FALSE;
  }
  if (ok)
    g_task_return_boolean(task, TRUE);
  else
    g_task_return_error(
        task,
        error ? error
              : g_error_new_literal(LD_ERROR, 1, "HTML conversion cancelled"));
}
static void html_job_free(gpointer data) {
  NativeHtmlJob *j = data;
  if (j->timeout)
    g_source_remove(j->timeout);
  g_object_unref(j->process);
  g_object_unref(j->cancel);
  json_node_free(j->request);
  g_free(j->input);
  g_free(j->output);
  g_free(j->diagnostic);
  g_free(j->page_id);
  g_free(j->document);
  g_free(j);
}
static void html_send(Client *c, const char *id, JsonNode *result,
                      GError *error) {
  JsonNode *response = json_object_node();
  JsonObject *o = json_node_get_object(response);
  json_object_set_string_member(o, "id", id);
  json_object_set_boolean_member(o, "ok", result != NULL);
  if (result)
    json_object_set_member(o, "result", result);
  else {
    const char *message = error ? error->message : "HTML operation failed";
    json_object_set_string_member(o, "error", message);
    json_object_set_string_member(o, "code",
                                  strstr(message, "DRAWING_CHANGED:")
                                      ? "DRAWING_CHANGED"
                                  : strstr(message, "CONFLICT:") ? "CONFLICT"
                                  : strstr(message, "BUSY:")     ? "BUSY"
                                                                 : "INVALID");
  }
  gboolean ok = !c->closing && send_node(c, response);
  json_node_free(response);
  c->handling = FALSE;
  if (!ok)
    client_close(c);
}
static void html_done(GObject *object, GAsyncResult *res, gpointer data) {
  NativeHtmlJob *j = data;
  GError *error = NULL;
  gboolean ok = g_task_propagate_boolean(G_TASK(res), &error);
  if (j->timeout) {
    g_source_remove(j->timeout);
    j->timeout = 0;
  }
  Bridge *b = j->bridge;
  if (b->html_job == j)
    b->html_job = NULL;
  Client *c = j->client;
  if (!c) {
    g_clear_error(&error);
    return;
  }
  c->html_job = NULL;
  c->handling = TRUE;
  App *a = b->app;
  if (strcmp(j->document, a->doc->id) || j->generation != a->doc->generation) {
    g_clear_error(&error);
    fail(&error, "DRAWING_CHANGED: inspect before composing again");
    ok = FALSE;
  } else if (j->revision != a->doc->rev) {
    g_clear_error(&error);
    fail(&error,
         "CONFLICT: canvas changed during compilation; inspect before editing");
    ok = FALSE;
  } else if (j->timed_out) {
    g_clear_error(&error);
    fail(&error, "HTML compiler exceeded 10 seconds");
    ok = FALSE;
  }
  JsonObject *args = json_object_get_object_member(
      json_node_get_object(j->request), "arguments");
  JsonNode *compiled = NULL, *result = NULL;
  HtmlPage *page = NULL;
  if (ok && (!j->output || !g_utf8_validate(j->output, -1, NULL))) {
    fail(&error, "Invalid HTML compiler response");
    ok = FALSE;
  }
  if (ok) {
    compiled = json_parse(j->output, &error);
    ok = compiled && JSON_NODE_HOLDS_OBJECT(compiled);
    if (!ok && !error)
      fail(&error, "Invalid HTML compiler response");
  }
  if (ok) {
    JsonObject *o = json_node_get_object(compiled);
    JsonNode *on = json_object_has_member(o, "objects")
                       ? json_object_get_member(o, "objects")
                       : NULL;
    if (strcmp(jstr(o, "profile", ""),
               j->profile == 2 ? "native-2" : "native-1")) {
      fail(&error, "HTML compiler returned the wrong profile");
    } else if (!on || !JSON_NODE_HOLDS_ARRAY(on)) {
      fail(&error, "HTML compiler omitted objects");
    } else {
      JsonArray *objects = json_node_get_array(on);
      HtmlPage *old = a->doc->html_pages
                          ? g_hash_table_lookup(a->doc->html_pages, j->page_id)
                          : NULL;
      if (html_locked(a, old, objects)) {
        fail(&error, "BUSY: an HTML page object is being edited");
        ok = FALSE;
      }
      if (ok)
        page = html_page_new(j->page_id, jstr(args, "html", ""), objects, j->x,
                             j->y, j->width, jnum(o, "height", NAN), j->dpi,
                             &error);
      if (ok && !page)
        ok = FALSE;
      if (page)
        page->profile = j->profile;
      guint64 before = a->doc->rev;
      gboolean dry = jbool(args, "dry_run", FALSE);
      if (ok)
        ok = !a->playing ||
             fail(&error, "BUSY: exit prototype preview before applying HTML");
      if (ok)
        ok = doc_apply_html(a->doc, j->page_id, page, objects,
                            jstr(args, "actor", "agent"), dry, &error);
      if (ok) {
        gboolean changed = a->doc->rev != before;
        if (changed) {
          app_reveal_editor(a, FALSE);
          app_changed(a, jstr(args, "actor", "agent"));
        }
        result = html_feedback(c, args, page, FALSE, changed, dry, &error);
        if (result && json_object_has_member(o, "compiler")) {
          JsonNode *stats =
              json_node_copy(json_object_get_member(o, "compiler"));
          if (JSON_NODE_HOLDS_OBJECT(stats))
            json_object_set_boolean_member(json_node_get_object(stats),
                                           "launched", TRUE);
          json_object_set_member(json_node_get_object(result), "compiler",
                                 stats);
        }
        app_schedule_cleanup(a);
      }
    }
  }
  html_page_unref(page);
  if (compiled)
    json_node_free(compiled);
  html_send(c, jstr(json_node_get_object(j->request), "id", ""), result, error);
  g_clear_error(&error);
}
static char *html_helper(void) {
  const char *override = g_getenv("SIDESKETCH_HTML_HELPER");
  if (override && *override)
    return g_strdup(override);
  char *exe = g_file_read_link("/proc/self/exe", NULL),
       *dir = exe ? g_path_get_dirname(exe) : g_strdup(".");
  char *helper = g_build_filename(dir, "sidesketch-html", NULL);
  if (!g_file_test(helper, G_FILE_TEST_IS_EXECUTABLE)) {
    g_free(helper);
    helper = g_build_filename(dir, "..", "libexec", "sidesketch-html", NULL);
  }
  g_free(exe);
  g_free(dir);
  return helper;
}
static gboolean html_start(Client *c, JsonNode *request, JsonNode **immediate,
                           GError **error) {
  Bridge *b = c->bridge;
  App *a = b->app;
  if (a->playing)
    return fail(error, "BUSY: exit prototype preview before composing HTML");
  JsonObject *req = json_node_get_object(request);
  JsonNode *an = json_object_has_member(req, "arguments")
                     ? json_object_get_member(req, "arguments")
                     : NULL;
  if (!an || !JSON_NODE_HOLDS_OBJECT(an)) {
    fail(error, "HTML composition requires arguments");
    return FALSE;
  }
  JsonObject *args = json_node_get_object(an);
  if (!agent_validate("compose_html", args, error))
    return FALSE;
  JsonObject *ref = json_object_get_object_member(args, "canvas");
  if (strcmp(jstr(ref, "session", ""), b->session) ||
      strcmp(jstr(ref, "document", ""), a->doc->id) ||
      jnum(ref, "generation", -1) != a->doc->generation) {
    fail(error, "DRAWING_CHANGED: inspect intended canvas");
    return FALSE;
  }
  if (jnum(ref, "revision", -1) != a->doc->rev) {
    fail(error, "CONFLICT: inspect canvas before composing HTML");
    return FALSE;
  }
  if (b->html_job) {
    fail(error, "BUSY: one HTML compilation is already running");
    return FALSE;
  }
  const char *given = jstr(args, "page_id", NULL);
  char *id = given ? g_strdup(given) : g_uuid_string_random();
  if (!*id) {
    g_free(id);
    fail(error, "page_id must not be empty");
    return FALSE;
  }
  HtmlPage *old =
      a->doc->html_pages ? g_hash_table_lookup(a->doc->html_pages, id) : NULL;
  guint profile =
      !strcmp(jstr(args, "profile",
                   old && old->profile == 1 ? "native-1" : "native-2"),
              "native-2")
          ? 2
          : 1;
  if (old && old->paused && !jbool(args, "resume", FALSE)) {
    g_free(id);
    fail(error, "CONFLICT: HTML page is paused after native revisions. Inspect "
                "it and preserve changes with native edits, or explicitly "
                "resume from fresh HTML.");
    return FALSE;
  }
  if (!old && (!json_object_has_member(args, "x") ||
               !json_object_has_member(args, "y") ||
               !json_object_has_member(args, "width"))) {
    g_free(id);
    fail(error, "New HTML pages require x, y and width");
    return FALSE;
  }
  if (html_locked(a, old, NULL)) {
    g_free(id);
    fail(error, "BUSY: an HTML page object is being edited");
    return FALSE;
  }
  double x = jnum(args, "x", old ? old->x : 0),
         y = jnum(args, "y", old ? old->y : 0),
         width = jnum(args, "width", old ? old->width : 0);
  double dpi = pango_cairo_font_map_get_resolution(
      PANGO_CAIRO_FONT_MAP(pango_cairo_font_map_get_default()));
  if (dpi <= 0)
    dpi = 96;
  if (old && old->profile == profile && !old->paused && x == old->x &&
      y == old->y && width == old->width && dpi == old->dpi &&
      !strcmp(html_page_source(old), jstr(args, "html", ""))) {
    *immediate = html_feedback(c, args, old, FALSE, FALSE,
                               jbool(args, "dry_run", FALSE), error);
    if (*immediate) {
      JsonObject *stats = json_object_new();
      json_object_set_boolean_member(stats, "launched", FALSE);
      json_object_set_object_member(json_node_get_object(*immediate),
                                    "compiler", stats);
    }
    g_free(id);
    return FALSE;
  }
  char *helper = html_helper();
  GSubprocess *process = g_subprocess_new(G_SUBPROCESS_FLAGS_STDIN_PIPE |
                                              G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                              G_SUBPROCESS_FLAGS_STDERR_PIPE,
                                          error, helper, NULL);
  g_free(helper);
  if (!process) {
    g_free(id);
    return FALSE;
  }
  NativeHtmlJob *j = g_new0(NativeHtmlJob, 1);
  j->bridge = b;
  j->client = c;
  j->process = process;
  j->cancel = g_cancellable_new();
  j->request = request;
  j->page_id = id;
  j->document = g_strdup(a->doc->id);
  j->generation = a->doc->generation;
  j->revision = a->doc->rev;
  j->x = x;
  j->y = y;
  j->width = width;
  j->dpi = dpi;
  j->profile = profile;
  JsonNode *job = json_object_node();
  JsonObject *o = json_node_get_object(job);
  json_object_set_string_member(o, "profile",
                                profile == 2 ? "native-2" : "native-1");
  json_object_set_string_member(o, "source", jstr(args, "html", ""));
  json_object_set_string_member(o, "page_id", id);
  json_object_set_double_member(o, "x", x);
  json_object_set_double_member(o, "y", y);
  json_object_set_double_member(o, "width", width);
  json_object_set_double_member(o, "dpi", dpi);
  j->input = json_string(job, FALSE);
  json_node_free(job);
  b->html_job = j;
  c->html_job = j;
  j->timeout = g_timeout_add(10000, html_timeout, j);
  GTask *task = g_task_new(NULL, j->cancel, html_done, j);
  g_task_set_check_cancellable(task, FALSE);
  g_task_set_task_data(task, j, html_job_free);
  g_task_run_in_thread(task, html_worker);
  g_object_unref(task);
  return TRUE;
}
