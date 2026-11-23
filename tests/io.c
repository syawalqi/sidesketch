#include "ld.h"
#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <sys/stat.h>
#include <unistd.h>

static void remove_tree(const char *path) {
  GStatBuf st;
  if (g_lstat(path, &st) < 0)
    return;
  if (S_ISDIR(st.st_mode)) {
    GDir *dir = g_dir_open(path, 0, NULL);
    const char *name;
    while (dir && (name = g_dir_read_name(dir))) {
      char *child = g_build_filename(path, name, NULL);
      remove_tree(child);
      g_free(child);
    }
    if (dir)
      g_dir_close(dir);
    g_rmdir(path);
  } else
    g_unlink(path);
}
static char *root(void) {
  GError *error = NULL;
  char *path = g_dir_make_tmp("ss-file-io-XXXXXX", &error);
  g_assert_no_error(error);
  return path;
}
static char *contents(const char *path) {
  char *data = NULL;
  g_assert_true(g_file_get_contents(path, &data, NULL, NULL));
  return data;
}
static void expect_contents(const char *path, const char *expected) {
  char *data = contents(path);
  g_assert_cmpstr(data, ==, expected);
  g_free(data);
}
static char *document(int version, const char *name) {
  return g_strdup_printf(
      "{\"version\":%d,\"id\":\"fixture\",\"name\":\"%s\",\"objects\":[]}",
      version, name);
}
static void backups(void) {
  char *dir = root();
  for (int version = 1; version <= 5; version++) {
    char *path = g_strdup_printf("%s/v%d.ldv.json", dir, version);
    char *bak = g_strconcat(path, ".bak", NULL);
    char *before = document(version, "before"),
         *after = document(version, "after");
    g_assert_true(doc_write_snapshot(path, before, NULL));
    g_assert_true(doc_write_snapshot(path, after, NULL));
    expect_contents(path, after);
    expect_contents(bak, before);
    char *upgrade = document(4, "upgrade"), *last = document(4, "last");
    g_assert_true(doc_write_snapshot(path, upgrade, NULL));
    expect_contents(bak, after);
    g_assert_true(doc_write_snapshot(path, last, NULL));
    expect_contents(bak, upgrade);
    g_free(upgrade);
    g_free(last);
    g_free(before);
    g_free(after);
    g_free(bak);
    g_free(path);
  }
  remove_tree(dir);
  g_free(dir);
}
static void html_backup(void) {
  char *dir = root(), *path = g_build_filename(dir, "source.ldv.json", NULL);
  Doc *d = doc_new("HTML");
  Shape *s = shape_new("rectangle", 10, 20, 100, 50);
  g_ptr_array_add(d->shapes, s);
  JsonArray *objects = json_array_new();
  JsonNode *node = shape_json(s);
  json_object_set_string_member(json_node_get_object(node), "_html_element",
                                "button");
  json_array_add_element(objects, node);
  HtmlPage *page = html_page_new("page", "<button id='button'>Hi</button>",
                                 objects, 10, 20, 360, 100, 96, NULL);
  g_assert_nonnull(page);
  page->profile = 2;
  d->html_pages = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                        (GDestroyNotify)html_page_unref);
  g_hash_table_insert(d->html_pages, g_strdup("page"), page);
  d->format = 4;
  g_assert_true(doc_lock(d, path, NULL));
  g_assert_true(doc_save(d, NULL));
  char *before = contents(path);
  d->rev++;
  d->dirty = TRUE;
  g_assert_true(doc_save(d, NULL));
  char *bak = g_strconcat(path, ".bak", NULL);
  expect_contents(bak, before);
  Doc *loaded = doc_new("backup");
  g_assert_true(doc_load(loaded, bak, NULL));
  HtmlPage *restored = g_hash_table_lookup(loaded->html_pages, "page");
  g_assert_cmpstr(html_page_source(restored), ==, html_page_source(page));
  g_assert_cmpuint(restored->profile, ==, 2);
  doc_free(loaded);
  doc_free(d);
  json_array_unref(objects);
  g_free(before);
  g_free(path);
  g_free(bak);
  remove_tree(dir);
  g_free(dir);
}
static void export_aliases(void) {
  char *dir = root(), *path = g_build_filename(dir, "drawing.ldv.json", NULL);
  Doc *d = doc_new("Export source");
  g_ptr_array_add(d->shapes, shape_new("rectangle", 0, 0, 100, 100));
  g_assert_true(doc_lock(d, path, NULL));
  g_assert_true(doc_save(d, NULL));
  char *before = contents(path);
  char *alias = g_build_filename(dir, "alias", NULL);
  g_assert_cmpint(symlink(dir, alias), ==, 0);
  char *directory_alias = g_build_filename(alias, "drawing.ldv.json", NULL);
  char *file_alias = g_build_filename(dir, "file-alias", NULL);
  char *hard_alias = g_build_filename(dir, "hard-alias", NULL);
  g_assert_cmpint(symlink(path, file_alias), ==, 0);
  g_assert_cmpint(link(path, hard_alias), ==, 0);
  const char *paths[] = {path, directory_alias, file_alias, hard_alias};
  for (guint i = 0; i < G_N_ELEMENTS(paths); i++) {
    for (guint k = 0; k < 3; k++) {
      GError *error = NULL;
      ExportOptions options = {.format = k ? "png" : "svg", .scale = 1};
      gboolean ok =
          k == 2 ? file_write_contents(paths[i], d->path, "text", 4, &error)
                 : export_image_options(d, paths[i], &options, &error);
      g_assert_false(ok);
      g_assert_nonnull(strstr(error->message, "editable drawing"));
      g_clear_error(&error);
      expect_contents(path, before);
    }
  }
  for (int k = 0; k < 2; k++) {
    char *output = g_strdup_printf("%s/export.%s", dir, k ? "png" : "svg");
    char *old_tmp = g_strconcat(output, ".tmp", NULL);
    g_assert_cmpint(symlink(path, old_tmp), ==, 0);
    ExportOptions options = {.format = k ? "png" : "svg", .scale = 1};
    g_assert_true(export_image_options(d, output, &options, NULL));
    expect_contents(path, before);
    g_assert_true(g_file_test(old_tmp, G_FILE_TEST_IS_SYMLINK));
    g_free(output);
    g_free(old_tmp);
  }
  doc_free(d);
  g_free(before);
  g_free(path);
  g_free(alias);
  g_free(directory_alias);
  g_free(file_alias);
  g_free(hard_alias);
  remove_tree(dir);
  g_free(dir);
}
static void pinned_and_concurrent(void) {
  char *dir = root(), *path = g_build_filename(dir, "drawing", NULL);
  g_assert_true(g_file_set_contents(path, "source", -1, NULL));
  char *sub = g_build_filename(dir, "sub", NULL),
       *alias = g_build_filename(dir, "alias", NULL);
  g_assert_cmpint(g_mkdir(sub, 0700), ==, 0);
  g_assert_cmpint(symlink(sub, alias), ==, 0);
  char *destination = g_build_filename(alias, "drawing", NULL);
  FileTarget *a = file_target_open(destination, path, NULL);
  g_assert_nonnull(a);
  g_assert_cmpint(g_unlink(alias), ==, 0);
  g_assert_cmpint(symlink(dir, alias), ==, 0);
  g_assert_true(file_target_write(a, "export", 6, NULL));
  g_assert_true(file_target_commit(a, NULL));
  file_target_free(a);
  expect_contents(path, "source");
  char *pinned = g_build_filename(sub, "drawing", NULL);
  expect_contents(pinned, "export");
  a = file_target_open(pinned, path, NULL);
  FileTarget *b = file_target_open(pinned, path, NULL);
  g_assert_nonnull(a);
  g_assert_nonnull(b);
  g_assert_true(file_target_write(a, "first", 5, NULL));
  g_assert_true(file_target_write(b, "second", 6, NULL));
  g_assert_true(file_target_commit(a, NULL));
  g_assert_true(file_target_commit(b, NULL));
  file_target_free(a);
  file_target_free(b);
  expect_contents(pinned, "second");
  a = file_target_open(pinned, path, NULL);
  g_assert_cmpint(g_unlink(pinned), ==, 0);
  g_assert_cmpint(link(path, pinned), ==, 0);
  GError *error = NULL;
  g_assert_false(file_target_commit(a, &error));
  g_assert_nonnull(strstr(error->message, "editable drawing"));
  g_clear_error(&error);
  file_target_free(a);
  expect_contents(path, "source");
  g_free(path);
  g_free(sub);
  g_free(alias);
  g_free(destination);
  g_free(pinned);
  remove_tree(dir);
  g_free(dir);
}
static void failures(void) {
  char *dir = root(), *path = g_build_filename(dir, "drawing.ldv.json", NULL);
  char *bak = g_strconcat(path, ".bak", NULL);
  char *before = document(4, "before"), *after = document(4, "after");
  for (int stage = IO_WRITE; stage <= IO_DIRECTORY_SYNC; stage++) {
    for (guint skip = 0; skip < 2; skip++) {
      g_assert_true(g_file_set_contents(path, before, -1, NULL));
      g_assert_true(g_file_set_contents(bak, "old-backup", -1, NULL));
      file_io_test_fail(stage, skip);
      GError *error = NULL;
      g_assert_false(doc_write_snapshot(path, after, &error));
      g_assert_nonnull(error);
      if (stage == IO_DIRECTORY_SYNC && skip == 1) {
        expect_contents(path, after);
        g_assert_nonnull(strstr(error->message, "durability is uncertain"));
      } else
        expect_contents(path, before);
      g_clear_error(&error);
      file_io_test_reset();
    }
  }
  g_free(before);
  g_free(after);
  g_free(bak);
  g_free(path);
  remove_tree(dir);
  g_free(dir);
}
static void recovery(void) {
  char *dir = root(), *path = g_build_filename(dir, "drawing.ldv.json", NULL);
  char *bak = g_strconcat(path, ".bak", NULL), *good = document(4, "Recovered");
  g_assert_true(g_file_set_contents(path, "damaged", -1, NULL));
  g_assert_true(g_file_set_contents(bak, good, -1, NULL));
  file_io_test_fail(IO_WRITE, 0);
  GError *error = NULL;
  gboolean saved = TRUE;
  Doc *d = doc_recover(path, &saved, &error);
  g_assert_nonnull(d);
  g_assert_false(saved);
  g_assert_nonnull(error);
  g_assert_true(d->dirty);
  g_assert_true(d->preserve_backup);
  expect_contents(path, "damaged");
  expect_contents(bak, good);
  g_clear_error(&error);
  file_io_test_reset();
  DocSnapshot *snapshot = doc_snapshot(d, NULL);
  g_assert_true(snapshot->preserve_backup);
  g_assert_true(doc_write_segments(path, snapshot, NULL));
  doc_snapshot_free(snapshot);
  expect_contents(bak, good);
  g_assert_true(doc_save(d, NULL));
  g_assert_false(d->dirty);
  g_assert_false(d->preserve_backup);
  expect_contents(bak, good);
  doc_free(d);
  /* A separate failed recovery remains available for Save As. */
  g_assert_true(g_file_set_contents(path, "damaged again", -1, NULL));
  file_io_test_fail(IO_WRITE, 0);
  d = doc_recover(path, &saved, &error);
  g_assert_nonnull(d);
  g_assert_false(saved);
  g_clear_error(&error);
  file_io_test_reset();
  char *copy = g_build_filename(dir, "rescued.ldv.json", NULL);
  g_assert_true(doc_save_as(d, copy, NULL));
  g_assert_false(d->dirty);
  g_assert_false(d->preserve_backup);
  expect_contents(path, "damaged again");
  expect_contents(bak, good);
  doc_free(d);
  g_free(copy);
  g_free(good);
  g_free(path);
  g_free(bak);
  remove_tree(dir);
  g_free(dir);
}
static void directory_creation(void) {
  char *dir = root();
  for (guint skip = 0; skip < 4; skip++) {
    char *parent = g_strdup_printf("%s/nested%u", dir, skip);
    char *child = g_build_filename(parent, "child", NULL);
    GError *error = NULL;
    file_io_test_fail(IO_DIRECTORY_SYNC, skip);
    g_assert_false(file_make_parents(child, &error));
    g_assert_nonnull(error);
    g_clear_error(&error);
    file_io_test_reset();
    g_assert_true(file_make_parents(child, &error));
    g_assert_no_error(error);
    char *path = g_build_filename(child, "drawing", NULL);
    g_assert_true(file_write_contents(path, NULL, "durable", 7, &error));
    g_assert_no_error(error);
    expect_contents(path, "durable");
    g_free(path);
    g_free(child);
    g_free(parent);
  }
  remove_tree(dir);
  g_free(dir);
}
static void expect_exists(const char *path, gboolean should_exist) {
  GStatBuf st;
  g_assert_true((g_lstat(path, &st) == 0) == should_exist);
}
static void draft_ownership_and_promotion(void) {
  char *root_dir = root();
  char *xdg = g_build_filename(root_dir, "xdg", NULL);
  const char *prev_xdg = g_getenv("XDG_DATA_HOME");
  char *saved_xdg = g_strdup(prev_xdg);
  g_setenv("XDG_DATA_HOME", xdg, TRUE);

  char *drawings = g_build_filename(xdg, LD_STORAGE_ID, "drawings", NULL);
  char *external = g_build_filename(root_dir, "external", NULL);
  g_assert_cmpint(g_mkdir_with_parents(external, 0700), ==, 0);

  /* 1. Owned draft marker creation, JSON fields, and restart recognition. */
  Doc *draft = doc_new("Untitled");
  char *orig_id = g_strdup(draft->id);
  char *draft_path =
      g_strdup_printf("%s/untitled-%s.ldv.json", drawings, orig_id);
  g_assert_true(doc_lock(draft, draft_path, NULL));
  g_assert_true(doc_save(draft, NULL));
  draft->dirty = TRUE;
  draft->rev++;
  g_assert_true(doc_save(draft, NULL)); /* Creates draft.bak */
  g_assert_true(doc_mark_owned_draft(draft, NULL));

  char *draft_bak = g_strconcat(draft_path, ".bak", NULL);
  char *draft_marker = g_strconcat(draft_path, ".draft", NULL);
  char *draft_lock = g_strconcat(draft_path, ".lock", NULL);
  expect_exists(draft_path, TRUE);
  expect_exists(draft_bak, TRUE);
  expect_exists(draft_marker, TRUE);
  expect_exists(draft_lock, TRUE);

  char *marker_text = contents(draft_marker);
  JsonNode *mnode = json_parse(marker_text, NULL);
  g_assert_nonnull(mnode);
  JsonObject *mo = json_node_get_object(mnode);
  g_assert_cmpint(json_object_get_int_member(mo, "version"), ==, 1);
  g_assert_cmpstr(jstr(mo, "kind", ""), ==, "sidesketch-internal-draft");
  g_assert_cmpstr(jstr(mo, "document_id", ""), ==, orig_id);
  char *base = g_path_get_basename(draft_path);
  g_assert_cmpstr(jstr(mo, "filename", ""), ==, base);
  g_free(base);
  json_node_free(mnode);
  g_free(marker_text);

  g_assert_true(doc_is_owned_draft(draft_path, orig_id));
  doc_free(draft); /* End initial process lock before simulated restart. */

  /* Restart simulation: reload from disk in a fresh Doc. */
  Doc *reloaded = doc_new("Untitled");
  g_assert_true(doc_load(reloaded, draft_path, NULL));
  g_assert_cmpstr(reloaded->id, ==, orig_id);
  g_assert_true(doc_is_owned_draft(reloaded->path, reloaded->id));

  /* 2. Preserve unmarked legacy files, external files, symlinks, hardlinks,
   * and replaced files. */
  char *legacy = g_build_filename(drawings, "untitled-legacy.ldv.json", NULL);
  char *legacy_bak = g_strconcat(legacy, ".bak", NULL);
  g_assert_true(g_file_set_contents(
      legacy, "{\"version\":5,\"id\":\"legacy-1\",\"objects\":[]}", -1, NULL));
  g_assert_true(g_file_set_contents(
      legacy_bak, "{\"version\":5,\"id\":\"legacy-1\",\"objects\":[]}", -1,
      NULL));
  GError *err = NULL;
  g_assert_false(doc_is_owned_draft(legacy, NULL));
  g_assert_false(doc_remove_owned_draft(legacy, NULL, NULL, &err));
  g_assert_nonnull(err);
  g_clear_error(&err);
  expect_exists(legacy, TRUE);
  expect_exists(legacy_bak, TRUE);

  char *outside = g_build_filename(external, "untitled-outside.ldv.json", NULL);
  g_assert_true(g_file_set_contents(
      outside, "{\"version\":5,\"id\":\"out-1\",\"objects\":[]}", -1, NULL));
  g_assert_false(doc_is_owned_draft(outside, NULL));
  g_assert_false(doc_remove_owned_draft(outside, NULL, NULL, &err));
  g_assert_nonnull(err);
  g_clear_error(&err);
  expect_exists(outside, TRUE);

  char *symlink_draft = g_build_filename(drawings, "untitled-link.ldv.json", NULL);
  g_assert_cmpint(symlink(draft_path, symlink_draft), ==, 0);
  g_assert_false(doc_is_owned_draft(symlink_draft, NULL));
  g_assert_false(doc_remove_owned_draft(symlink_draft, NULL, NULL, &err));
  g_assert_nonnull(err);
  g_clear_error(&err);
  expect_exists(symlink_draft, TRUE);
  expect_exists(draft_path, TRUE);
  g_unlink(symlink_draft);
  g_free(symlink_draft);

  /* Hardlink alias increases st_nlink > 1, so alias-bearing draft is preserved. */
  char *hardlink = g_build_filename(external, "hard-alias.ldv.json", NULL);
  g_assert_cmpint(link(draft_path, hardlink), ==, 0);
  g_assert_false(doc_is_owned_draft(draft_path, orig_id));
  g_assert_false(doc_remove_owned_draft(draft_path, orig_id, NULL, &err));
  g_assert_nonnull(err);
  g_clear_error(&err);
  expect_exists(draft_path, TRUE);
  expect_exists(draft_marker, TRUE);
  g_unlink(hardlink);
  g_free(hardlink);
  g_assert_true(doc_is_owned_draft(draft_path, orig_id));

  /* Replaced draft content on disk (different document ID) is preserved. */
  char *saved_draft_bytes = contents(draft_path);
  g_assert_true(g_file_set_contents(
      draft_path, "{\"version\":5,\"id\":\"foreign-doc\",\"objects\":[]}", -1,
      NULL));
  g_assert_false(doc_is_owned_draft(draft_path, NULL));
  g_assert_false(doc_remove_owned_draft(draft_path, orig_id, NULL, &err));
  g_assert_nonnull(err);
  g_clear_error(&err);
  expect_exists(draft_path, TRUE);
  expect_exists(draft_marker, TRUE);
  g_assert_true(g_file_set_contents(draft_path, saved_draft_bytes, -1, NULL));
  g_free(saved_draft_bytes);

  /* Same-path protection never unlinks when dest == source. */
  g_assert_false(
      doc_remove_owned_draft(draft_path, orig_id, draft_path, &err));
  g_assert_nonnull(err);
  g_clear_error(&err);
  expect_exists(draft_path, TRUE);
  expect_exists(draft_bak, TRUE);
  expect_exists(draft_marker, TRUE);

  /* 3. Fault-injected marker write recovers cleanly on retry. */
  Doc *fault_doc = doc_new("Fault");
  char *fault_path =
      g_strdup_printf("%s/untitled-%s.ldv.json", drawings, fault_doc->id);
  g_assert_true(doc_lock(fault_doc, fault_path, NULL));
  g_assert_true(doc_save(fault_doc, NULL));
  file_io_test_fail(IO_RENAME, 0);
  g_assert_false(doc_mark_owned_draft(fault_doc, &err));
  g_assert_nonnull(err);
  g_clear_error(&err);
  file_io_test_reset();
  g_assert_false(doc_is_owned_draft(fault_path, fault_doc->id));
  g_assert_true(doc_mark_owned_draft(fault_doc, &err));
  g_assert_no_error(err);
  g_assert_true(doc_is_owned_draft(fault_path, fault_doc->id));

  /* Mismatched .bak beside an owned draft is preserved while draft + marker go. */
  char *fault_bak = g_strconcat(fault_path, ".bak", NULL);
  char *fault_marker = g_strconcat(fault_path, ".draft", NULL);
  g_assert_true(g_file_set_contents(
      fault_bak, "{\"version\":5,\"id\":\"other-doc\",\"objects\":[]}", -1,
      NULL));
  g_assert_true(doc_remove_owned_draft(fault_path, fault_doc->id, NULL, &err));
  g_assert_no_error(err);
  expect_exists(fault_path, FALSE);
  expect_exists(fault_marker, FALSE);
  expect_exists(fault_bak, TRUE);
  g_free(fault_bak);
  g_free(fault_marker);
  g_free(fault_path);
  doc_free(fault_doc);

  /* 4. Unwritable drawings directory reports error on cleanup, preserves
   * destination, and succeeds once writable. */
  char *dest = g_build_filename(external, "My Design.ldv.json", NULL);
  g_assert_true(doc_save_as(reloaded, dest, &err));
  g_assert_no_error(err);
  if (geteuid() != 0) {
    g_assert_cmpint(chmod(drawings, 0500), ==, 0);
    g_assert_false(doc_remove_owned_draft(draft_path, orig_id, dest, &err));
    g_assert_nonnull(err);
    g_clear_error(&err);
    expect_exists(draft_path, TRUE);
    expect_exists(draft_bak, TRUE);
    expect_exists(draft_marker, TRUE);
    expect_exists(dest, TRUE);
    g_assert_cmpint(chmod(drawings, 0700), ==, 0);
  }
  g_assert_true(doc_remove_owned_draft(draft_path, orig_id, dest, &err));
  g_assert_no_error(err);
  expect_exists(draft_path, FALSE);
  expect_exists(draft_bak, FALSE);
  expect_exists(draft_marker, FALSE);
  expect_exists(draft_lock, TRUE); /* Lock markers stay consistent with doc_lock. */
  expect_exists(dest, TRUE);

  doc_free(reloaded);
  g_free(dest);
  g_free(outside);
  g_free(legacy_bak);
  g_free(legacy);
  g_free(draft_lock);
  g_free(draft_marker);
  g_free(draft_bak);
  g_free(draft_path);
  g_free(orig_id);
  g_free(external);
  g_free(drawings);
  if (saved_xdg)
    g_setenv("XDG_DATA_HOME", saved_xdg, TRUE);
  else
    g_unsetenv("XDG_DATA_HOME");
  g_free(saved_xdg);
  g_free(xdg);
  remove_tree(root_dir);
  g_free(root_dir);
}

static char *make_owned_draft(const char *drawings, char **out_id) {
  Doc *doc = doc_new("Untitled");
  char *id = g_strdup(doc->id);
  char *path = g_strdup_printf("%s/untitled-%s.ldv.json", drawings, id);
  g_assert_true(doc_lock(doc, path, NULL));
  g_assert_true(doc_save(doc, NULL));
  doc->dirty = TRUE;
  doc->rev++;
  g_assert_true(doc_save(doc, NULL)); /* Creates .bak */
  g_assert_true(doc_mark_owned_draft(doc, NULL));
  doc_free(doc);
  if (out_id)
    *out_id = id;
  else
    g_free(id);
  return path;
}

static void draft_fifo_nonblocking(void) {
  char *root_dir = root();
  char *xdg = g_build_filename(root_dir, "xdg", NULL);
  const char *prev_xdg = g_getenv("XDG_DATA_HOME");
  char *saved_xdg = g_strdup(prev_xdg);
  g_setenv("XDG_DATA_HOME", xdg, TRUE);
  char *drawings = g_build_filename(xdg, LD_STORAGE_ID, "drawings", NULL);

  /* 1. FIFO at .draft marker must never block doc_is_owned_draft or cleanup. */
  char *id1 = NULL;
  char *p1 = make_owned_draft(drawings, &id1);
  char *m1 = g_strconcat(p1, ".draft", NULL);
  g_assert_cmpint(g_unlink(m1), ==, 0);
  g_assert_cmpint(mkfifo(m1, 0600), ==, 0);
  g_assert_false(doc_is_owned_draft(p1, id1));
  GError *err = NULL;
  g_assert_false(doc_remove_owned_draft(p1, id1, NULL, &err));
  g_assert_nonnull(err);
  g_clear_error(&err);
  GStatBuf st;
  g_assert_cmpint(g_lstat(m1, &st), ==, 0);
  g_assert_true(S_ISFIFO(st.st_mode));
  expect_exists(p1, TRUE);
  g_free(m1);
  g_free(p1);
  g_free(id1);

  /* 2. FIFO at .bak must never block verification or cleanup; removes draft +
   * marker while preserving unrelated FIFO .bak. */
  char *id2 = NULL;
  char *p2 = make_owned_draft(drawings, &id2);
  char *b2 = g_strconcat(p2, ".bak", NULL);
  char *m2 = g_strconcat(p2, ".draft", NULL);
  g_assert_cmpint(g_unlink(b2), ==, 0);
  g_assert_cmpint(mkfifo(b2, 0600), ==, 0);
  g_assert_true(doc_is_owned_draft(p2, id2));
  g_assert_true(doc_remove_owned_draft(p2, id2, NULL, &err));
  g_assert_no_error(err);
  expect_exists(p2, FALSE);
  expect_exists(m2, FALSE);
  g_assert_cmpint(g_lstat(b2, &st), ==, 0);
  g_assert_true(S_ISFIFO(st.st_mode));
  g_free(m2);
  g_free(b2);
  g_free(p2);
  g_free(id2);

  /* 3. FIFO at draft path itself must never block. */
  char *id3 = NULL;
  char *p3 = make_owned_draft(drawings, &id3);
  char *m3 = g_strconcat(p3, ".draft", NULL);
  g_assert_cmpint(g_unlink(p3), ==, 0);
  g_assert_cmpint(mkfifo(p3, 0600), ==, 0);
  g_assert_false(doc_is_owned_draft(p3, id3));
  g_assert_false(doc_remove_owned_draft(p3, id3, NULL, &err));
  g_assert_nonnull(err);
  g_clear_error(&err);
  g_assert_cmpint(g_lstat(p3, &st), ==, 0);
  g_assert_true(S_ISFIFO(st.st_mode));
  expect_exists(m3, TRUE);
  g_free(m3);
  g_free(p3);
  g_free(id3);

  g_free(drawings);
  if (saved_xdg)
    g_setenv("XDG_DATA_HOME", saved_xdg, TRUE);
  else
    g_unsetenv("XDG_DATA_HOME");
  g_free(saved_xdg);
  g_free(xdg);
  remove_tree(root_dir);
  g_free(root_dir);
}

typedef enum {
  TAMPER_DRAFT_REPLACE_BEFORE_CLAIM = 1,
  TAMPER_BAK_REPLACE_BEFORE_CLAIM,
  TAMPER_BAK_FIFO_BEFORE_CLAIM,
  TAMPER_MARKER_REPLACE_BEFORE_CLAIM,
  TAMPER_MARKER_FIFO_BEFORE_CLAIM,
  TAMPER_CLAIMED_DRAFT_BEFORE_UNLINK,
} TamperMode;

typedef struct {
  TamperMode mode;
  int fired;
} TamperCtx;

static void cleanup_tamper_hook(const char *stage, const char *dir_path,
                                const char *target_name, gpointer user_data) {
  TamperCtx *ctx = user_data;
  char *target = g_build_filename(dir_path, target_name, NULL);
  if (!strcmp(stage, "before-claim")) {
    if (ctx->mode == TAMPER_DRAFT_REPLACE_BEFORE_CLAIM) {
      ctx->fired++;
      g_assert_true(g_file_set_contents(
          target, "{\"version\":5,\"id\":\"foreign-draft\",\"objects\":[]}",
          -1, NULL));
    } else if (ctx->mode == TAMPER_BAK_REPLACE_BEFORE_CLAIM) {
      ctx->fired++;
      char *bak = g_strconcat(target, ".bak", NULL);
      g_assert_true(g_file_set_contents(
          bak, "{\"version\":5,\"id\":\"foreign-bak\",\"objects\":[]}", -1,
          NULL));
      g_free(bak);
    } else if (ctx->mode == TAMPER_BAK_FIFO_BEFORE_CLAIM) {
      ctx->fired++;
      char *bak = g_strconcat(target, ".bak", NULL);
      g_assert_cmpint(g_unlink(bak), ==, 0);
      g_assert_cmpint(mkfifo(bak, 0600), ==, 0);
      g_free(bak);
    } else if (ctx->mode == TAMPER_MARKER_REPLACE_BEFORE_CLAIM) {
      ctx->fired++;
      char *marker = g_strconcat(target, ".draft", NULL);
      g_assert_true(g_file_set_contents(
          marker,
          "{\"version\":1,\"kind\":\"sidesketch-internal-draft\","
          "\"document_id\":\"foreign-marker\"}",
          -1, NULL));
      g_free(marker);
    } else if (ctx->mode == TAMPER_MARKER_FIFO_BEFORE_CLAIM) {
      ctx->fired++;
      char *marker = g_strconcat(target, ".draft", NULL);
      g_assert_cmpint(g_unlink(marker), ==, 0);
      g_assert_cmpint(mkfifo(marker, 0600), ==, 0);
      g_free(marker);
    }
  } else if (!strcmp(stage, "before-unlink") &&
             ctx->mode == TAMPER_CLAIMED_DRAFT_BEFORE_UNLINK) {
    ctx->fired++;
    g_assert_true(g_file_set_contents(
        target, "{\"version\":5,\"id\":\"tampered-claim\",\"objects\":[]}", -1,
        NULL));
  }
  g_free(target);
}

static void draft_replacement_during_cleanup(void) {
  char *root_dir = root();
  char *xdg = g_build_filename(root_dir, "xdg", NULL);
  const char *prev_xdg = g_getenv("XDG_DATA_HOME");
  char *saved_xdg = g_strdup(prev_xdg);
  g_setenv("XDG_DATA_HOME", xdg, TRUE);
  char *drawings = g_build_filename(xdg, LD_STORAGE_ID, "drawings", NULL);
  GError *err = NULL;

  /* 1. Replacing verified draft before claim fails cleanup and preserves file. */
  char *id1 = NULL;
  char *p1 = make_owned_draft(drawings, &id1);
  char *b1 = g_strconcat(p1, ".bak", NULL);
  char *m1 = g_strconcat(p1, ".draft", NULL);
  TamperCtx ctx = {.mode = TAMPER_DRAFT_REPLACE_BEFORE_CLAIM, .fired = 0};
  doc_cleanup_set_test_hook(cleanup_tamper_hook, &ctx);
  g_assert_false(doc_remove_owned_draft(p1, id1, NULL, &err));
  doc_cleanup_set_test_hook(NULL, NULL);
  g_assert_cmpint(ctx.fired, ==, 1);
  g_assert_nonnull(err);
  g_clear_error(&err);
  char *c1 = contents(p1);
  g_assert_nonnull(strstr(c1, "foreign-draft"));
  g_free(c1);
  expect_exists(b1, TRUE);
  expect_exists(m1, TRUE);
  g_free(m1);
  g_free(b1);
  g_free(p1);
  g_free(id1);

  /* 2. Replacing verified .bak before claim fails cleanup and restores all. */
  char *id2 = NULL;
  char *p2 = make_owned_draft(drawings, &id2);
  char *b2 = g_strconcat(p2, ".bak", NULL);
  char *m2 = g_strconcat(p2, ".draft", NULL);
  ctx = (TamperCtx){.mode = TAMPER_BAK_REPLACE_BEFORE_CLAIM, .fired = 0};
  doc_cleanup_set_test_hook(cleanup_tamper_hook, &ctx);
  g_assert_false(doc_remove_owned_draft(p2, id2, NULL, &err));
  doc_cleanup_set_test_hook(NULL, NULL);
  g_assert_cmpint(ctx.fired, ==, 1);
  g_assert_nonnull(err);
  g_clear_error(&err);
  char *c2 = contents(b2);
  g_assert_nonnull(strstr(c2, "foreign-bak"));
  g_free(c2);
  expect_exists(p2, TRUE);
  expect_exists(m2, TRUE);
  g_free(m2);
  g_free(b2);
  g_free(p2);
  g_free(id2);

  /* 3. Swapping verified .bak to a FIFO before claim fails without blocking. */
  char *id3 = NULL;
  char *p3 = make_owned_draft(drawings, &id3);
  char *b3 = g_strconcat(p3, ".bak", NULL);
  char *m3 = g_strconcat(p3, ".draft", NULL);
  ctx = (TamperCtx){.mode = TAMPER_BAK_FIFO_BEFORE_CLAIM, .fired = 0};
  doc_cleanup_set_test_hook(cleanup_tamper_hook, &ctx);
  g_assert_false(doc_remove_owned_draft(p3, id3, NULL, &err));
  doc_cleanup_set_test_hook(NULL, NULL);
  g_assert_cmpint(ctx.fired, ==, 1);
  g_assert_nonnull(err);
  g_clear_error(&err);
  GStatBuf st;
  g_assert_cmpint(g_lstat(b3, &st), ==, 0);
  g_assert_true(S_ISFIFO(st.st_mode));
  expect_exists(p3, TRUE);
  expect_exists(m3, TRUE);
  g_free(m3);
  g_free(b3);
  g_free(p3);
  g_free(id3);

  /* 4. Replacing verified .draft marker before claim fails and restores all. */
  char *id4 = NULL;
  char *p4 = make_owned_draft(drawings, &id4);
  char *b4 = g_strconcat(p4, ".bak", NULL);
  char *m4 = g_strconcat(p4, ".draft", NULL);
  ctx = (TamperCtx){.mode = TAMPER_MARKER_REPLACE_BEFORE_CLAIM, .fired = 0};
  doc_cleanup_set_test_hook(cleanup_tamper_hook, &ctx);
  g_assert_false(doc_remove_owned_draft(p4, id4, NULL, &err));
  doc_cleanup_set_test_hook(NULL, NULL);
  g_assert_cmpint(ctx.fired, ==, 1);
  g_assert_nonnull(err);
  g_clear_error(&err);
  char *c4 = contents(m4);
  g_assert_nonnull(strstr(c4, "foreign-marker"));
  g_free(c4);
  expect_exists(p4, TRUE);
  expect_exists(b4, TRUE);
  g_free(m4);
  g_free(b4);
  g_free(p4);
  g_free(id4);

  /* 5. Swapping verified .draft marker to a FIFO before claim fails cleanly. */
  char *id5 = NULL;
  char *p5 = make_owned_draft(drawings, &id5);
  char *b5 = g_strconcat(p5, ".bak", NULL);
  char *m5 = g_strconcat(p5, ".draft", NULL);
  ctx = (TamperCtx){.mode = TAMPER_MARKER_FIFO_BEFORE_CLAIM, .fired = 0};
  doc_cleanup_set_test_hook(cleanup_tamper_hook, &ctx);
  g_assert_false(doc_remove_owned_draft(p5, id5, NULL, &err));
  doc_cleanup_set_test_hook(NULL, NULL);
  g_assert_cmpint(ctx.fired, ==, 1);
  g_assert_nonnull(err);
  g_clear_error(&err);
  g_assert_cmpint(g_lstat(m5, &st), ==, 0);
  g_assert_true(S_ISFIFO(st.st_mode));
  expect_exists(p5, TRUE);
  expect_exists(b5, TRUE);
  g_free(m5);
  g_free(b5);
  g_free(p5);
  g_free(id5);

  /* 6. Replacing the claimed entry before unlink is caught by inode check. */
  char *id6 = NULL;
  char *p6 = make_owned_draft(drawings, &id6);
  char *b6 = g_strconcat(p6, ".bak", NULL);
  char *m6 = g_strconcat(p6, ".draft", NULL);
  ctx = (TamperCtx){.mode = TAMPER_CLAIMED_DRAFT_BEFORE_UNLINK, .fired = 0};
  doc_cleanup_set_test_hook(cleanup_tamper_hook, &ctx);
  g_assert_false(doc_remove_owned_draft(p6, id6, NULL, &err));
  doc_cleanup_set_test_hook(NULL, NULL);
  g_assert_cmpint(ctx.fired, ==, 1);
  g_assert_nonnull(err);
  g_clear_error(&err);
  char *c6 = contents(p6);
  g_assert_nonnull(strstr(c6, "tampered-claim"));
  g_free(c6);
  expect_exists(b6, TRUE);
  expect_exists(m6, TRUE);
  g_free(m6);
  g_free(b6);
  g_free(p6);
  g_free(id6);

  g_free(drawings);
  if (saved_xdg)
    g_setenv("XDG_DATA_HOME", saved_xdg, TRUE);
  else
    g_unsetenv("XDG_DATA_HOME");
  g_free(saved_xdg);
  g_free(xdg);
  remove_tree(root_dir);
  g_free(root_dir);
}

typedef struct {
  int mode;
  const char *id;
  const char *original;
  guint deletes;
  gboolean fired;
} RepairCtx;

static void repair_hook(const char *stage, const char *dir, const char *name,
                        gpointer user_data) {
  RepairCtx *ctx = user_data;
  if (!strcmp(stage, "before-claim") && ctx->mode <= 3) {
    char *target = g_build_filename(dir, name, NULL);
    if (ctx->mode == 1 || ctx->mode == 2) {
      char *sibling =
          g_strconcat(target, ctx->mode == 1 ? ".bak" : ".draft", NULL);
      g_free(target);
      target = sibling;
    }
    char *replacement =
        ctx->mode == 2 ? contents(target)
                       : g_strdup_printf("{\"version\":5,\"id\":\"%s\","
                                         "\"name\":\"newer external revision\","
                                         "\"revision\":99,\"objects\":[]}",
                                         ctx->id);
    if (ctx->mode == 3) {
      int fd = open(target, O_WRONLY | O_TRUNC | O_CLOEXEC);
      g_assert_cmpint(fd, >=, 0);
      g_assert_cmpint(write(fd, replacement, strlen(replacement)), ==,
                      (ssize_t)strlen(replacement));
      close(fd);
    } else {
      GStatBuf before, after;
      g_assert_cmpint(g_stat(target, &before), ==, 0);
      g_assert_true(g_file_set_contents(target, replacement, -1, NULL));
      g_assert_cmpint(g_stat(target, &after), ==, 0);
      g_assert_true(before.st_ino != after.st_ino);
    }
    ctx->fired = TRUE;
    g_free(replacement);
    g_free(target);
  } else if (!strcmp(stage, "before-unlink") && ctx->mode == 4) {
    g_assert_cmpint(chmod(dir, 0500), ==, 0);
    ctx->fired = TRUE;
  } else if (!strcmp(stage, "before-unlink") && ctx->mode == 5) {
    char *claim = g_build_filename(dir, name, NULL);
    g_assert_true(g_file_set_contents(
        claim, "{\"id\":\"claimed replacement\",\"objects\":[]}", -1, NULL));
    g_assert_true(g_file_set_contents(
        ctx->original, "{\"id\":\"new owner at original\",\"objects\":[]}", -1,
        NULL));
    g_free(claim);
    ctx->fired = TRUE;
  } else if (!strcmp(stage, "unlink-entry") && ctx->mode == 6 &&
             ++ctx->deletes == 2) {
    /* Backup removal succeeded; fail removal and restoration of the rest. */
    g_assert_cmpint(chmod(dir, 0500), ==, 0);
    ctx->fired = TRUE;
  }
}

static void draft_preclaim_identity(void) {
  char *dir = root();
  char *saved_xdg = g_strdup(g_getenv("XDG_DATA_HOME"));
  g_setenv("XDG_DATA_HOME", dir, TRUE);
  char *drawings = g_build_filename(dir, LD_STORAGE_ID, "drawings", NULL);
  for (int mode = 0; mode < 4; mode++) {
    char *id = NULL, *path = make_owned_draft(drawings, &id);
    char *bak = g_strconcat(path, ".bak", NULL);
    char *marker = g_strconcat(path, ".draft", NULL);
    char *dest = g_strdup_printf("%s/destination-%d.ldv.json", dir, mode);
    Doc *active = doc_new("Promotion");
    g_assert_true(doc_load(active, path, NULL));
    g_assert_true(doc_save_as(active, dest, NULL));
    RepairCtx ctx = {.mode = mode, .id = id};
    doc_cleanup_set_test_hook(repair_hook, &ctx);
    GError *error = NULL;
    g_assert_false(doc_remove_owned_draft(path, id, dest, &error));
    doc_cleanup_set_test_hook(NULL, NULL);
    g_assert_true(ctx.fired);
    g_assert_nonnull(error);
    g_clear_error(&error);
    expect_exists(path, TRUE);
    expect_exists(bak, TRUE);
    expect_exists(marker, TRUE);
    if (mode != 2) {
      char *newer = contents(mode == 1 ? bak : path);
      g_assert_nonnull(strstr(newer, "newer external revision"));
      g_free(newer);
    }
    char *destination = contents(dest);
    g_assert_null(strstr(destination, "newer external revision"));
    g_free(destination);
    g_assert_cmpstr(active->path, ==, dest);
    g_assert_false(active->dirty);
    doc_free(active);
    g_free(path);
    g_free(id);
    g_free(bak);
    g_free(marker);
    g_free(dest);
  }
  g_free(drawings);
  if (saved_xdg)
    g_setenv("XDG_DATA_HOME", saved_xdg, TRUE);
  else
    g_unsetenv("XDG_DATA_HOME");
  g_free(saved_xdg);
  remove_tree(dir);
  g_free(dir);
}

static void draft_rollback_recovery(void) {
  char *dir = root();
  char *saved_xdg = g_strdup(g_getenv("XDG_DATA_HOME"));
  g_setenv("XDG_DATA_HOME", dir, TRUE);
  char *drawings = g_build_filename(dir, LD_STORAGE_ID, "drawings", NULL);
  for (int mode = 4; mode <= 6; mode++) {
    if (geteuid() == 0 && mode != 5)
      continue; /* root bypasses the permission-loss injection. */
    char *id = NULL, *path = make_owned_draft(drawings, &id);
    char *bak = g_strconcat(path, ".bak", NULL);
    char *marker = g_strconcat(path, ".draft", NULL);
    char *dest = g_strdup_printf("%s/destination-%d.ldv.json", dir, mode);
    Doc *active = doc_new("Promotion");
    g_assert_true(doc_load(active, path, NULL));
    g_assert_true(doc_save_as(active, dest, NULL));
    RepairCtx ctx = {.mode = mode, .original = path};
    doc_cleanup_set_test_hook(repair_hook, &ctx);
    GError *error = NULL;
    g_assert_false(doc_remove_owned_draft(path, id, dest, &error));
    doc_cleanup_set_test_hook(NULL, NULL);
    g_assert_true(ctx.fired);
    g_assert_nonnull(error);
    g_assert_nonnull(strstr(error->message, "Recovery file:"));
    g_assert_cmpint(chmod(drawings, 0700), ==, 0);
    guint claims = 0;
    GDir *scan = g_dir_open(drawings, 0, NULL);
    const char *name;
    while ((name = g_dir_read_name(scan))) {
      if (!g_str_has_prefix(name, ".sidesketch-claim-"))
        continue;
      claims++;
      g_assert_true(g_str_has_suffix(name, ".held"));
      g_assert_false(g_str_has_suffix(name, ".ldv.json"));
      const char *original_name = strstr(name, "--");
      g_assert_nonnull(original_name);
      original_name += 2;
      char *original_base = g_strndup(original_name, strlen(original_name) - 5);
      char *original = g_build_filename(drawings, original_base, NULL);
      char *retained = g_build_filename(drawings, name, NULL);
      char *mapping = g_strdup_printf("Original: %s\nRecovery file: %s",
                                      original, retained);
      g_assert_nonnull(strstr(error->message, mapping));
      char *data = contents(retained);
      if (mode == 5) {
        g_assert_cmpstr(original, ==, path);
        g_assert_nonnull(strstr(data, "claimed replacement"));
        char *new_owner = contents(path);
        g_assert_nonnull(strstr(new_owner, "new owner at original"));
        g_free(new_owner);
        g_unlink(
            retained); /* Preserve the new owner; discard test-only claim. */
      } else {
        expect_exists(original, FALSE);
        g_assert_cmpint(g_rename(retained, original), ==, 0);
      }
      g_free(data);
      g_free(original_base);
      g_free(original);
      g_free(retained);
      g_free(mapping);
    }
    g_dir_close(scan);
    g_assert_cmpuint(claims, ==, mode == 4 ? 3 : mode == 5 ? 1 : 2);
    expect_exists(path, TRUE);
    expect_exists(marker, TRUE);
    expect_exists(bak, mode != 6);
    expect_exists(dest, TRUE);
    g_assert_cmpstr(active->path, ==, dest);
    g_assert_false(active->dirty);
    if (mode != 5)
      g_assert_true(doc_is_owned_draft(path, id));
    g_clear_error(&error);
    doc_free(active);
    g_free(path);
    g_free(id);
    g_free(bak);
    g_free(marker);
    g_free(dest);
  }

  /* A long basename must fail before even the first claim is renamed. */
  char *long_base = g_strnfill(210, 'a');
  char *filename = g_strconcat(long_base, ".ldv.json", NULL);
  char *path = g_build_filename(drawings, filename, NULL);
  char *marker = g_strconcat(path, ".draft", NULL);
  Doc *long_doc = doc_new("Long basename");
  g_assert_true(doc_lock(long_doc, path, NULL));
  g_assert_true(doc_save(long_doc, NULL));
  g_assert_true(doc_mark_owned_draft(long_doc, NULL));
  GError *error = NULL;
  g_assert_false(doc_remove_owned_draft(path, long_doc->id, NULL, &error));
  g_assert_nonnull(strstr(error->message, "too long"));
  g_clear_error(&error);
  expect_exists(path, TRUE);
  expect_exists(marker, TRUE);
  GDir *scan = g_dir_open(drawings, 0, NULL);
  const char *name;
  while ((name = g_dir_read_name(scan)))
    g_assert_false(g_str_has_prefix(name, ".sidesketch-claim-"));
  g_dir_close(scan);
  doc_free(long_doc);
  g_free(filename);
  g_free(long_base);
  g_free(path);
  g_free(marker);
  g_free(drawings);
  if (saved_xdg)
    g_setenv("XDG_DATA_HOME", saved_xdg, TRUE);
  else
    g_unsetenv("XDG_DATA_HOME");
  g_free(saved_xdg);
  remove_tree(dir);
  g_free(dir);
}

static void format6_upgrade_backup_and_future_version_guard(void) {
  char *dir = g_dir_make_tmp("ss-r2-io-XXXXXX", NULL);
  char *path = g_build_filename(dir, "upgrade.ldv.json", NULL);
  char *bak = g_strconcat(path, ".bak", NULL);
  char *v6bak = g_strconcat(path, ".v6.bak", NULL);
  char *prev6 = g_strconcat(path, ".pre-v6.bak", NULL);

  /* 1. Format 5 saves keep normal .bak behavior. */
  Doc *d = doc_new("Upgrade Doc");
  g_assert_true(doc_lock(d, path, NULL));
  JsonNode *c1 = json_parse(
      "[{\"op\":\"create\",\"shape\":{\"id\":\"f1\",\"type\":\"frame\","
      "\"label\":\"S1\",\"x\":0,\"y\":0,\"w\":390,\"h\":600}}]",
      NULL);
  g_assert_true(doc_apply(d, json_node_get_array(c1), "test", NULL));
  json_node_free(c1);
  g_assert_cmpint(d->format, ==, 5);
  g_assert_true(doc_save(d, NULL));
  JsonNode *c2 = json_parse(
      "[{\"op\":\"create\",\"shape\":{\"id\":\"r1\",\"type\":\"rectangle\","
      "\"screen\":\"f1\",\"x\":20,\"y\":20,\"w\":120,\"h\":40}}]",
      NULL);
  g_assert_true(doc_apply(d, json_node_get_array(c2), "test", NULL));
  json_node_free(c2);
  g_assert_true(doc_save(d, NULL));
  expect_exists(path, TRUE);
  expect_exists(bak, TRUE);
  expect_exists(v6bak, FALSE);
  expect_exists(prev6, FALSE);

  gchar *f5_bytes = NULL;
  gsize f5_len = 0;
  g_assert_true(g_file_get_contents(path, &f5_bytes, &f5_len, NULL));

  /* 2a. Failed upgrade during .pre-v6.bak commit (IO_RENAME call 0) leaves
   * format-5 drawing and legacy .bak completely intact. */
  JsonNode *c3 = json_parse(
      "[{\"op\":\"update\",\"id\":\"r1\",\"changes\":{\"role\":\"hero\"}}]",
      NULL);
  g_assert_true(doc_apply(d, json_node_get_array(c3), "test", NULL));
  json_node_free(c3);
  g_assert_cmpint(d->format, ==, 6);
  file_io_test_fail(IO_RENAME, 0);
  GError *err = NULL;
  g_assert_false(doc_save(d, &err));
  g_assert_nonnull(err);
  g_clear_error(&err);
  file_io_test_reset();
  expect_exists(bak, TRUE);
  expect_exists(prev6, FALSE);

  /* 2b. Failed upgrade on final drawing rename (IO_RENAME call 1, after
   * .pre-v6.bak commit & .bak removal) still leaves format-5 drawing intact
   * and preserves the exact format-5 copy at .pre-v6.bak. */
  file_io_test_fail(IO_RENAME, 1);
  g_assert_false(doc_save(d, &err));
  g_assert_nonnull(err);
  g_clear_error(&err);
  file_io_test_reset();
  gchar *after_fail = NULL;
  gsize after_fail_len = 0;
  g_assert_true(g_file_get_contents(path, &after_fail, &after_fail_len, NULL));
  g_assert_cmpuint(after_fail_len, ==, f5_len);
  g_assert_cmpmem(after_fail, after_fail_len, f5_bytes, f5_len);
  g_free(after_fail);
  expect_exists(prev6, TRUE);
  expect_exists(bak, FALSE);

  /* 3. Successful first upgrade to format 6 moves format-5 backup to
   * .pre-v6.bak and removes legacy .bak before committing format 6. */
  g_assert_true(doc_save(d, &err));
  g_assert_no_error(err);
  expect_exists(path, TRUE);
  expect_exists(bak, FALSE);
  expect_exists(prev6, TRUE);
  expect_exists(v6bak, FALSE);
  gchar *pre_bytes = NULL;
  gsize pre_len = 0;
  g_assert_true(g_file_get_contents(prev6, &pre_bytes, &pre_len, NULL));
  g_assert_cmpuint(pre_len, ==, f5_len);
  g_assert_cmpmem(pre_bytes, pre_len, f5_bytes, f5_len);
  g_free(pre_bytes);
  g_free(f5_bytes);

  /* 4. Repeated format-6 save rotates previous format-6 save into .v6.bak,
   * keeps .bak absent, and preserves .pre-v6.bak untouched. */
  gchar *v6_first = NULL;
  gsize v6_first_len = 0;
  g_assert_true(g_file_get_contents(path, &v6_first, &v6_first_len, NULL));
  JsonNode *c4 = json_parse(
      "[{\"op\":\"update\",\"id\":\"r1\",\"changes\":{\"label\":\"Saved v6\"}}]",
      NULL);
  g_assert_true(doc_apply(d, json_node_get_array(c4), "test", NULL));
  json_node_free(c4);
  g_assert_true(doc_save(d, &err));
  g_assert_no_error(err);
  expect_exists(bak, FALSE);
  expect_exists(v6bak, TRUE);
  expect_exists(prev6, TRUE);
  gchar *v6bak_bytes = NULL;
  gsize v6bak_len = 0;
  g_assert_true(g_file_get_contents(v6bak, &v6bak_bytes, &v6bak_len, NULL));
  g_assert_cmpuint(v6bak_len, ==, v6_first_len);
  g_assert_cmpmem(v6bak_bytes, v6bak_len, v6_first, v6_first_len);
  g_free(v6bak_bytes);
  g_free(v6_first);
  doc_free(d);

  /* 5. Corrupt format-6 drawing recovers cleanly from .v6.bak. */
  g_assert_true(g_file_set_contents(path, "{corrupt", -1, NULL));
  gboolean saved = FALSE;
  Doc *rec = doc_recover(path, &saved, &err);
  g_assert_no_error(err);
  g_assert_nonnull(rec);
  g_assert_true(saved);
  g_assert_cmpint(rec->format, ==, 6);
  g_assert_cmpstr(doc_find(rec, "r1")->role, ==, "hero");
  expect_exists(bak, FALSE);
  expect_exists(v6bak, TRUE);
  doc_free(rec);

  /* 6. Future format 7 returns distinct LD_DOC_ERROR_UNSUPPORTED_VERSION and
   * refuses recovery while preserving both drawing and backup bytes. */
  const char *v7 = "{\"version\":7,\"id\":\"future\",\"name\":\"Future\",\"revision\":1,\"objects\":[]}";
  g_assert_true(g_file_set_contents(path, v7, -1, NULL));
  Doc *future = doc_new("Future");
  g_assert_false(doc_load(future, path, &err));
  g_assert_true(
      g_error_matches(err, LD_DOC_ERROR, LD_DOC_ERROR_UNSUPPORTED_VERSION));
  g_clear_error(&err);
  doc_free(future);
  saved = FALSE;
  g_assert_null(doc_recover(path, &saved, &err));
  g_assert_false(saved);
  g_assert_true(
      g_error_matches(err, LD_DOC_ERROR, LD_DOC_ERROR_UNSUPPORTED_VERSION));
  g_clear_error(&err);
  gchar *still_v7 = NULL;
  g_assert_true(g_file_get_contents(path, &still_v7, NULL, NULL));
  g_assert_cmpstr(still_v7, ==, v7);
  g_free(still_v7);

  /* 7. Save As overwrite of an existing format-5 destination (with .bak)
   * preserves destination's format-5 bytes in .pre-v6.bak and removes .bak. */
  char *sa_dest = g_build_filename(dir, "save-as-dest.ldv.json", NULL);
  char *sa_bak = g_strconcat(sa_dest, ".bak", NULL);
  char *sa_prev6 = g_strconcat(sa_dest, ".pre-v6.bak", NULL);
  Doc *dest_f5 = doc_new("Dest F5");
  g_assert_true(doc_lock(dest_f5, sa_dest, NULL));
  JsonNode *cd = json_parse(
      "[{\"op\":\"create\",\"shape\":{\"id\":\"f1\",\"type\":\"frame\","
      "\"label\":\"D\",\"x\":0,\"y\":0,\"w\":300,\"h\":400}}]",
      NULL);
  g_assert_true(doc_apply(dest_f5, json_node_get_array(cd), "test", NULL));
  json_node_free(cd);
  g_assert_true(doc_save(dest_f5, NULL));
  g_assert_true(doc_save(dest_f5, NULL));
  doc_free(dest_f5);
  expect_exists(sa_dest, TRUE);
  expect_exists(sa_bak, TRUE);
  gchar *dest_f5_bytes = NULL;
  gsize dest_f5_len = 0;
  g_assert_true(
      g_file_get_contents(sa_dest, &dest_f5_bytes, &dest_f5_len, NULL));
  Doc *src_v6 = doc_new("Src V6");
  JsonNode *cs = json_parse(
      "[{\"op\":\"create\",\"shape\":{\"id\":\"s1\",\"type\":\"rectangle\","
      "\"x\":10,\"y\":10,\"w\":80,\"h\":40,\"role\":\"hero\"}}]",
      NULL);
  g_assert_true(doc_apply(src_v6, json_node_get_array(cs), "test", NULL));
  json_node_free(cs);
  g_assert_cmpint(src_v6->format, ==, 6);
  g_assert_true(doc_lock(src_v6, sa_dest, &err));
  g_assert_no_error(err);
  g_assert_true(doc_save(src_v6, &err));
  g_assert_no_error(err);
  doc_free(src_v6);
  expect_exists(sa_bak, FALSE);
  expect_exists(sa_prev6, TRUE);
  gchar *sa_pre_bytes = NULL;
  gsize sa_pre_len = 0;
  g_assert_true(
      g_file_get_contents(sa_prev6, &sa_pre_bytes, &sa_pre_len, NULL));
  g_assert_cmpuint(sa_pre_len, ==, dest_f5_len);
  g_assert_cmpmem(sa_pre_bytes, sa_pre_len, dest_f5_bytes, dest_f5_len);
  g_free(sa_pre_bytes);
  g_free(dest_f5_bytes);
  g_free(sa_dest);
  g_free(sa_bak);
  g_free(sa_prev6);

  g_free(path);
  g_free(bak);
  g_free(v6bak);
  g_free(prev6);
  remove_tree(dir);
  g_free(dir);
}

static void recovery_prefers_newest_revision_and_preserves_bytes(void) {
  char *dir = g_dir_make_tmp("ss-r2-rev3-io-XXXXXX", NULL);
  char *path = g_build_filename(dir, "downgrade-recover.ldv.json", NULL);
  char *bak = g_strconcat(path, ".bak", NULL);
  char *v6bak = g_strconcat(path, ".v6.bak", NULL);
  char *prev6 = g_strconcat(path, ".pre-v6.bak", NULL);

  /* Save format 6 at rev 2, clear the last role, then save format 5 at rev 3
   * and rev 4 -> .v6.bak has rev 2 (f6), .bak has rev 3 (f5), primary has
   * rev 4 (f5). */
  Doc *d = doc_new("Role Clear Recovery");
  g_assert_true(doc_lock(d, path, NULL));
  JsonNode *c1 = json_parse(
      "[{\"op\":\"create\",\"shape\":{\"id\":\"f1\",\"type\":\"frame\","
      "\"label\":\"S1\",\"x\":0,\"y\":0,\"w\":390,\"h\":600}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"r1\",\"type\":\"rectangle\","
      "\"screen\":\"f1\",\"x\":20,\"y\":20,\"w\":120,\"h\":40,\"role\":\"hero\"}}]",
      NULL);
  g_assert_true(doc_apply(d, json_node_get_array(c1), "test", NULL));
  json_node_free(c1);
  JsonNode *c2 = json_parse(
      "[{\"op\":\"update\",\"id\":\"r1\",\"changes\":{\"label\":\"Rev2\"}}]",
      NULL);
  g_assert_true(doc_apply(d, json_node_get_array(c2), "test", NULL));
  json_node_free(c2);
  g_assert_cmpuint(d->rev, ==, 2);
  g_assert_cmpint(d->format, ==, 6);
  g_assert_true(doc_save(d, NULL));

  /* Rev 3: clear last role -> saves as format 5, writing rev 2 to .v6.bak. */
  JsonNode *c3 = json_parse(
      "[{\"op\":\"update\",\"id\":\"r1\",\"changes\":{\"role\":\"\"}}]", NULL);
  g_assert_true(doc_apply(d, json_node_get_array(c3), "test", NULL));
  json_node_free(c3);
  g_assert_cmpuint(d->rev, ==, 3);
  g_assert_cmpint(d->format, ==, 5);
  g_assert_true(doc_save(d, NULL));

  /* Rev 4: edit in format 5 -> writes rev 3 to .bak. */
  JsonNode *c4 = json_parse(
      "[{\"op\":\"update\",\"id\":\"r1\",\"changes\":{\"label\":\"Rev4\"}}]",
      NULL);
  g_assert_true(doc_apply(d, json_node_get_array(c4), "test", NULL));
  json_node_free(c4);
  g_assert_cmpuint(d->rev, ==, 4);
  g_assert_cmpint(d->format, ==, 5);
  g_assert_true(doc_save(d, NULL));
  doc_free(d);

  expect_exists(v6bak, TRUE);
  expect_exists(bak, TRUE);
  expect_exists(prev6, FALSE);

  gchar *v6_bytes = NULL, *bak_bytes = NULL;
  gsize v6_len = 0, bak_len = 0;
  g_assert_true(g_file_get_contents(v6bak, &v6_bytes, &v6_len, NULL));
  g_assert_true(g_file_get_contents(bak, &bak_bytes, &bak_len, NULL));

  /* Corrupt primary file; fail recovery write first (IO_WRITE). */
  g_assert_true(g_file_set_contents(path, "{corrupt rev4", -1, NULL));
  file_io_test_fail(IO_WRITE, 0);
  GError *err = NULL;
  gboolean saved = TRUE;
  Doc *rec = doc_recover(path, &saved, &err);
  file_io_test_reset();
  g_assert_nonnull(rec);
  g_assert_false(saved);
  g_assert_nonnull(err);
  g_clear_error(&err);
  g_assert_cmpuint(rec->rev, ==, 3);
  g_assert_cmpint(rec->format, ==, 5);
  g_assert_true(rec->dirty);
  g_assert_true(rec->preserve_backup);
  g_assert_cmpstr(doc_find(rec, "r1")->label, ==, "Rev2");

  /* Verify failed recovery write preserved primary & both backup files. */
  gchar *cur_bak = NULL, *cur_v6 = NULL;
  gsize cur_bak_len = 0, cur_v6_len = 0;
  g_assert_true(g_file_get_contents(bak, &cur_bak, &cur_bak_len, NULL));
  g_assert_cmpuint(cur_bak_len, ==, bak_len);
  g_assert_cmpmem(cur_bak, cur_bak_len, bak_bytes, bak_len);
  g_free(cur_bak);
  g_assert_true(g_file_get_contents(v6bak, &cur_v6, &cur_v6_len, NULL));
  g_assert_cmpuint(cur_v6_len, ==, v6_len);
  g_assert_cmpmem(cur_v6, cur_v6_len, v6_bytes, v6_len);
  g_free(cur_v6);

  /* Retry save succeeds cleanly and still preserves rev 3 .bak & rev 2 .v6.bak. */
  g_assert_true(doc_save(rec, &err));
  g_assert_no_error(err);
  g_assert_false(rec->dirty);
  g_assert_false(rec->preserve_backup);
  doc_free(rec);

  expect_exists(bak, TRUE);
  expect_exists(v6bak, TRUE);
  g_assert_true(g_file_get_contents(bak, &cur_bak, &cur_bak_len, NULL));
  g_assert_cmpuint(cur_bak_len, ==, bak_len);
  g_assert_cmpmem(cur_bak, cur_bak_len, bak_bytes, bak_len);
  g_free(cur_bak);
  g_assert_true(g_file_get_contents(v6bak, &cur_v6, &cur_v6_len, NULL));
  g_assert_cmpuint(cur_v6_len, ==, v6_len);
  g_assert_cmpmem(cur_v6, cur_v6_len, v6_bytes, v6_len);
  g_free(cur_v6);

  /* Format-7 drawing with unfamiliar shape reports UNSUPPORTED_VERSION with
   * upgrade guidance before shape validation and preserves backups. */
  const char *v7_unknown =
      "{\"objects\":[{\"id\":\"u1\",\"type\":\"future_table\",\"rows\":4}],"
      "\"version\":7,\"id\":\"fut-7\",\"name\":\"Future Shape\",\"revision\":9}";
  g_assert_true(g_file_set_contents(path, v7_unknown, -1, NULL));
  Doc *fut = doc_new("Future");
  g_assert_false(doc_load(fut, path, &err));
  g_assert_true(
      g_error_matches(err, LD_DOC_ERROR, LD_DOC_ERROR_UNSUPPORTED_VERSION));
  g_assert_nonnull(strstr(err->message, "UNSUPPORTED_VERSION"));
  g_assert_nonnull(strstr(err->message, "upgrade"));
  g_clear_error(&err);
  doc_free(fut);

  saved = FALSE;
  g_assert_null(doc_recover(path, &saved, &err));
  g_assert_false(saved);
  g_assert_true(
      g_error_matches(err, LD_DOC_ERROR, LD_DOC_ERROR_UNSUPPORTED_VERSION));
  g_clear_error(&err);

  g_assert_true(g_file_get_contents(bak, &cur_bak, &cur_bak_len, NULL));
  g_assert_cmpuint(cur_bak_len, ==, bak_len);
  g_assert_cmpmem(cur_bak, cur_bak_len, bak_bytes, bak_len);
  g_free(cur_bak);
  g_free(v6_bytes);
  g_free(bak_bytes);

  g_free(path);
  g_free(bak);
  g_free(v6bak);
  g_free(prev6);
  remove_tree(dir);
  g_free(dir);
}

static void save_as_identity_and_version_range(void) {
  char *dir = g_dir_make_tmp("ss-saveas-vrange-io-XXXXXX", NULL);
  char *path = g_build_filename(dir, "replaced.ldv.json", NULL);
  char *bak = g_strconcat(path, ".bak", NULL);
  char *v6bak = g_strconcat(path, ".v6.bak", NULL);
  char *prev6 = g_strconcat(path, ".pre-v6.bak", NULL);

  /* 1. Old drawing at `path`: .pre-v6.bak at rev 49 (f5), .v6.bak and primary
   * at rev 50 (f6). */
  Doc *old_doc = doc_new("Old Drawing");
  g_free(old_doc->id);
  old_doc->id = g_strdup("old-drawing");
  g_assert_true(doc_lock(old_doc, path, NULL));
  JsonNode *oc = json_parse(
      "[{\"op\":\"create\",\"shape\":{\"id\":\"r-old\",\"type\":\"rectangle\","
      "\"x\":10,\"y\":10,\"w\":80,\"h\":40,\"role\":\"hero\"}}]",
      NULL);
  g_assert_true(doc_apply(old_doc, json_node_get_array(oc), "test", NULL));
  json_node_free(oc);
  old_doc->rev = 49;
  old_doc->format = 5;
  {
    /* Seed .pre-v6.bak cleanly at rev 49, then save format 6 at rev 50 & 51. */
    char *s49 = doc_serialize(old_doc, NULL);
    g_assert_nonnull(s49);
    g_assert_true(g_file_set_contents(prev6, s49, -1, NULL));
    g_free(s49);
  }
  old_doc->rev = 50;
  old_doc->format = 6;
  g_assert_true(doc_save(old_doc, NULL));
  g_assert_true(doc_save(old_doc, NULL)); /* Wait for .v6.bak at rev 50 */
  g_usleep(2000);
  {
    /* Ensure primary is at rev 50 f6 and .v6.bak is rev 50 f6 before Save As. */
    char *cur = NULL;
    gsize cur_len = 0;
    g_assert_true(g_file_get_contents(path, &cur, &cur_len, NULL));
    g_assert_true(g_file_set_contents(v6bak, cur, cur_len, NULL));
    g_free(cur);
  }
  doc_free(old_doc);

  /* 2. Replace via doc_save_as with a format-2 drawing (distinct id), edit to
   * rev 2, save -> .bak holds replacement rev 1, .v6.bak holds old rev 50. */
  g_usleep(2000);
  Doc *rep = doc_new("Replacement Drawing");
  JsonNode *rc1 = json_parse(
      "[{\"op\":\"create\",\"shape\":{\"id\":\"r-new\",\"type\":\"rectangle\","
      "\"x\":20,\"y\":20,\"w\":120,\"h\":60,\"label\":\"Rep Rev1\"}}]",
      NULL);
  g_assert_true(doc_apply(rep, json_node_get_array(rc1), "test", NULL));
  json_node_free(rc1);
  g_assert_cmpint(rep->format, ==, 2);
  g_assert_cmpuint(rep->rev, ==, 1);
  GError *err = NULL;
  g_assert_true(doc_save_as(rep, path, &err));
  g_assert_no_error(err);

  g_usleep(2000);
  JsonNode *rc2 = json_parse(
      "[{\"op\":\"update\",\"id\":\"r-new\",\"changes\":{\"label\":\"Rep Rev2\"}}]",
      NULL);
  g_assert_true(doc_apply(rep, json_node_get_array(rc2), "test", NULL));
  json_node_free(rc2);
  g_assert_cmpuint(rep->rev, ==, 2);
  g_assert_true(doc_save(rep, &err));
  g_assert_no_error(err);
  char *rep_id = g_strdup(rep->id);
  doc_free(rep);

  gchar *bak_bytes = NULL, *v6_bytes = NULL, *pre_bytes = NULL;
  gsize bak_len = 0, v6_len = 0, pre_len = 0;
  g_assert_true(g_file_get_contents(bak, &bak_bytes, &bak_len, NULL));
  g_assert_true(g_file_get_contents(v6bak, &v6_bytes, &v6_len, NULL));
  g_assert_true(g_file_get_contents(prev6, &pre_bytes, &pre_len, NULL));

  /* Corrupt primary: recovery MUST pick replacement rev 1 (.bak), NOT old rev
   * 50 (.v6.bak), and MUST preserve all sidecar backups byte-identically. */
  g_assert_true(g_file_set_contents(path, "{corrupt replacement", -1, NULL));
  gboolean saved = FALSE;
  Doc *rec = doc_recover(path, &saved, &err);
  g_assert_nonnull(rec);
  g_assert_no_error(err);
  g_assert_true(saved);
  g_assert_cmpstr(rec->id, ==, rep_id);
  g_assert_cmpuint(rec->rev, ==, 1);
  g_assert_cmpint(rec->format, ==, 2);
  g_assert_cmpstr(doc_find(rec, "r-new")->label, ==, "Rep Rev1");

  gchar *cur_bak = NULL, *cur_v6 = NULL, *cur_pre = NULL;
  gsize cur_bak_len = 0, cur_v6_len = 0, cur_pre_len = 0;
  g_assert_true(g_file_get_contents(bak, &cur_bak, &cur_bak_len, NULL));
  g_assert_cmpuint(cur_bak_len, ==, bak_len);
  g_assert_cmpmem(cur_bak, cur_bak_len, bak_bytes, bak_len);
  g_free(cur_bak);
  g_assert_true(g_file_get_contents(v6bak, &cur_v6, &cur_v6_len, NULL));
  g_assert_cmpuint(cur_v6_len, ==, v6_len);
  g_assert_cmpmem(cur_v6, cur_v6_len, v6_bytes, v6_len);
  g_free(cur_v6);
  g_assert_true(g_file_get_contents(prev6, &cur_pre, &cur_pre_len, NULL));
  g_assert_cmpuint(cur_pre_len, ==, pre_len);
  g_assert_cmpmem(cur_pre, cur_pre_len, pre_bytes, pre_len);
  g_free(cur_pre);

  /* 3. Format-6 migration must NOT let old-drawing rev 49 in .pre-v6.bak block
   * migrating replacement's own rev 1 .bak into .pre-v6.bak! */
  JsonNode *rc3 = json_parse(
      "[{\"op\":\"update\",\"id\":\"r-new\",\"changes\":{\"role\":\"hero\"}}]",
      NULL);
  g_assert_true(doc_apply(rec, json_node_get_array(rc3), "test", NULL));
  json_node_free(rc3);
  g_assert_cmpint(rec->format, ==, 6);
  /* Simulate having only old-drawing rev 49 in .pre-v6.bak while .bak has
   * replacement rev 1 and current primary is already format 6. */
  g_assert_true(doc_save(rec, &err)); /* First format-6 save puts rev 1 in .pre-v6.bak */
  g_assert_no_error(err);
  g_assert_true(g_file_set_contents(bak, bak_bytes, bak_len, NULL));
  g_assert_true(g_file_set_contents(prev6, pre_bytes, pre_len, NULL));
  JsonNode *rc4 = json_parse(
      "[{\"op\":\"update\",\"id\":\"r-new\",\"changes\":{\"label\":\"Rep Rev3\"}}]",
      NULL);
  g_assert_true(doc_apply(rec, json_node_get_array(rc4), "test", NULL));
  json_node_free(rc4);
  g_assert_true(doc_save(rec, &err));
  g_assert_no_error(err);
  doc_free(rec);

  expect_exists(bak, FALSE);
  g_assert_true(g_file_get_contents(prev6, &cur_pre, &cur_pre_len, NULL));
  g_assert_cmpuint(cur_pre_len, ==, bak_len);
  g_assert_cmpmem(cur_pre, cur_pre_len, bak_bytes, bak_len);
  g_free(cur_pre);

  /* 4. Format-7 / 1,000,000 / 1,000,001 / 3,000,000,000 boundary check:
   * doc_load and doc_recover MUST refuse recovery across the full range. */
  g_assert_true(g_file_set_contents(bak, bak_bytes, bak_len, NULL));
  const char *versions[] = {"1000000", "1000001", "3000000000"};
  for (guint i = 0; i < G_N_ELEMENTS(versions); i++) {
    char *future = g_strdup_printf(
        "{\"objects\":[{\"id\":\"u%u\",\"type\":\"future_table\",\"rows\":2}],"
        "\"version\":%s,\"id\":\"fut-%s\",\"name\":\"Future\",\"revision\":1}",
        i, versions[i], versions[i]);
    g_assert_true(g_file_set_contents(path, future, -1, NULL));
    Doc *probe = doc_new("Future Probe");
    g_assert_false(doc_load(probe, path, &err));
    g_assert_true(
        g_error_matches(err, LD_DOC_ERROR, LD_DOC_ERROR_UNSUPPORTED_VERSION));
    g_assert_nonnull(strstr(err->message, "upgrade"));
    g_clear_error(&err);
    doc_free(probe);

    saved = FALSE;
    g_assert_null(doc_recover(path, &saved, &err));
    g_assert_false(saved);
    g_assert_true(
        g_error_matches(err, LD_DOC_ERROR, LD_DOC_ERROR_UNSUPPORTED_VERSION));
    g_clear_error(&err);

    gchar *after = NULL;
    g_assert_true(g_file_get_contents(path, &after, NULL, NULL));
    g_assert_cmpstr(after, ==, future);
    g_free(after);
    g_free(future);
  }

  g_free(rep_id);
  g_free(bak_bytes);
  g_free(v6_bytes);
  g_free(pre_bytes);
  g_free(path);
  g_free(bak);
  g_free(v6bak);
  g_free(prev6);
  remove_tree(dir);
  g_free(dir);
}

static void recovery_validates_and_preserves_distinct_bak(void) {
  char *dir = g_dir_make_tmp("ss-bak-preserve-io-XXXXXX", NULL);
  char *path = g_build_filename(dir, "probe.ldv.json", NULL);
  char *bak = g_strconcat(path, ".bak", NULL);
  char *v6bak = g_strconcat(path, ".v6.bak", NULL);
  char *prev6 = g_strconcat(path, ".pre-v6.bak", NULL);
  char *preserved = g_strconcat(path, ".bak.preserved", NULL);

  /* Case 1: .v6.bak (old-drawing f6 rev 50) has a newer timestamp than valid
   * distinct .bak (replacement f2 rev 1) while .pre-v6.bak holds old-drawing f5
   * rev 49. Recovery must preserve replacement .bak bytes in .bak.preserved
   * before unlinking .bak. */
  const char *pre_json =
      "{\"version\":5,\"id\":\"old-drawing\",\"name\":\"Old\",\"revision\":49,"
      "\"objects\":[]}";
  const char *v6_json =
      "{\"version\":6,\"id\":\"old-drawing\",\"name\":\"Old\",\"revision\":50,"
      "\"objects\":[{\"id\":\"s1\",\"type\":\"rectangle\",\"x\":10,\"y\":10,"
      "\"w\":60,\"h\":40,\"role\":\"hero\"}]}";
  const char *rep_json =
      "{\"version\":2,\"id\":\"replacement-doc\",\"name\":\"Replacement\","
      "\"revision\":1,\"objects\":[{\"id\":\"r1\",\"type\":\"rectangle\","
      "\"x\":20,\"y\":20,\"w\":80,\"h\":50,\"label\":\"Keep Me\"}]}";

  g_assert_true(g_file_set_contents(prev6, pre_json, -1, NULL));
  g_assert_true(g_file_set_contents(bak, rep_json, -1, NULL));
  g_assert_true(g_file_set_contents(v6bak, v6_json, -1, NULL));
  g_assert_true(g_file_set_contents(path, "{corrupt", -1, NULL));

  struct stat st;
  g_assert_cmpint(stat(bak, &st), ==, 0);
  struct timespec times[2] = {st.st_atim, st.st_mtim};
  times[1].tv_sec += 2;
  g_assert_cmpint(utimensat(AT_FDCWD, v6bak, times, 0), ==, 0);

  GError *err = NULL;
  gboolean saved = FALSE;
  Doc *rec = doc_recover(path, &saved, &err);
  g_assert_nonnull(rec);
  g_assert_no_error(err);
  g_assert_true(saved);
  g_assert_cmpstr(rec->id, ==, "old-drawing");
  g_assert_cmpuint(rec->rev, ==, 50);
  doc_free(rec);

  expect_exists(bak, FALSE);
  expect_exists(preserved, TRUE);
  expect_contents(preserved, rep_json);
  expect_contents(prev6, pre_json);
  expect_contents(v6bak, v6_json);

  /* Case 2: Invalid .bak (valid metadata rev 51, unknown shape) must NOT
   * overwrite valid .pre-v6.bak (rev 49) during format-6 recovery write. */
  g_unlink(preserved);
  const char *orig_pre =
      "{\"version\":5,\"id\":\"original\",\"name\":\"Orig\",\"revision\":49,"
      "\"objects\":[]}";
  const char *orig_v6 =
      "{\"version\":6,\"id\":\"original\",\"name\":\"Orig\",\"revision\":50,"
      "\"objects\":[{\"id\":\"s1\",\"type\":\"rectangle\",\"x\":10,\"y\":10,"
      "\"w\":60,\"h\":40,\"role\":\"hero\"}]}";
  const char *bad_bak =
      "{\"version\":5,\"id\":\"original\",\"name\":\"Bad Bak\",\"revision\":51,"
      "\"objects\":[{\"id\":\"u1\",\"type\":\"unrecognized-shape\"}]}";
  g_assert_true(g_file_set_contents(prev6, orig_pre, -1, NULL));
  g_assert_true(g_file_set_contents(v6bak, orig_v6, -1, NULL));
  g_assert_true(g_file_set_contents(bak, bad_bak, -1, NULL));
  g_assert_true(g_file_set_contents(path, "{corrupt", -1, NULL));

  saved = FALSE;
  rec = doc_recover(path, &saved, &err);
  g_assert_nonnull(rec);
  g_assert_no_error(err);
  g_assert_true(saved);
  g_assert_cmpstr(rec->id, ==, "original");
  g_assert_cmpuint(rec->rev, ==, 50);
  doc_free(rec);

  expect_exists(bak, FALSE);
  expect_exists(preserved, FALSE);
  expect_contents(prev6, orig_pre);
  expect_contents(v6bak, orig_v6);

  g_free(path);
  g_free(bak);
  g_free(v6bak);
  g_free(prev6);
  g_free(preserved);
  remove_tree(dir);
  g_free(dir);
}

static void recovery_archive_never_replaces(void) {
  g_autofree char *dir = root();
  g_autofree char *path = g_build_filename(dir, "drawing.ldv.json", NULL);
  g_autofree char *bak = g_strconcat(path, ".bak", NULL);
  g_autofree char *prev6 = g_strconcat(path, ".pre-v6.bak", NULL);
  g_autofree char *v6bak = g_strconcat(path, ".v6.bak", NULL);
  g_autofree char *archive = g_strconcat(path, ".bak.preserved", NULL);
  g_autofree char *extra = g_strconcat(archive, "-extra", NULL);
  const char *current = "{\"version\":6,\"id\":\"current\",\"objects\":[]}";
  const char *rollback = "{\"version\":5,\"id\":\"current\",\"objects\":[]}";
  g_assert_true(g_file_set_contents(extra, rollback, -1, NULL));
  g_assert_true(g_file_set_contents(prev6, rollback, -1, NULL));
  for (int i = 1; i <= 16; i++) {
    g_autofree char *slot = i == 1 ? g_strdup(archive)
                                  : g_strdup_printf("%s-%d", archive, i);
    g_autofree char *snapshot = g_strdup_printf(
        "{\"version\":5,\"id\":\"archived-%d\",\"objects\":[]}", i);
    g_assert_true(g_file_set_contents(slot, snapshot, -1, NULL));
  }

  for (int i = 17; i <= 18; i++) {
    g_autofree char *snapshot = g_strdup_printf(
        "{\"version\":5,\"id\":\"archived-%d\",\"objects\":[]}", i);
    g_assert_true(g_file_set_contents(path, "{corrupt", -1, NULL));
    g_assert_true(g_file_set_contents(bak, snapshot, -1, NULL));
    g_assert_true(g_file_set_contents(v6bak, current, -1, NULL));
    struct stat st;
    g_assert_cmpint(stat(bak, &st), ==, 0);
    struct timespec times[2] = {st.st_atim, st.st_mtim};
    times[1].tv_sec++;
    g_assert_cmpint(utimensat(AT_FDCWD, v6bak, times, 0), ==, 0);

    gboolean saved = FALSE;
    g_autoptr(GError) error = NULL;
    if (i == 17) {
      file_io_test_fail(IO_RENAME, 0);
      Doc *recovered = doc_recover(path, &saved, &error);
      file_io_test_reset();
      g_assert_nonnull(recovered);
      g_assert_false(saved);
      g_assert_nonnull(error);
      g_clear_error(&error);
      expect_contents(path, "{corrupt");
      expect_contents(bak, snapshot);
      doc_free(recovered);
    }
    Doc *recovered = doc_recover(path, &saved, &error);
    g_assert_no_error(error);
    g_assert_nonnull(recovered);
    g_assert_true(saved);
    g_assert_cmpstr(recovered->id, ==, "current");
    expect_exists(bak, FALSE);
    doc_free(recovered);
  }
  for (int i = 1; i <= 18; i++) {
    g_autofree char *slot = i == 1 ? g_strdup(archive)
                                  : g_strdup_printf("%s-%d", archive, i);
    g_autofree char *snapshot = g_strdup_printf(
        "{\"version\":5,\"id\":\"archived-%d\",\"objects\":[]}", i);
    expect_contents(slot, snapshot);
  }
  expect_contents(extra, rollback);
  expect_contents(v6bak, current);
  expect_contents(prev6, rollback);
  remove_tree(dir);
}

static void rotation_preserves_newer_format_backups(void) {
  g_autofree char *dir = root();
  const struct {
    int before, after;
    const char *slot;
  } cases[] = {{5, 5, ".bak"}, {5, 6, ".pre-v6.bak"},
               {6, 6, ".v6.bak"}, {6, 5, ".v6.bak"}};
  const char *future = "{\"version\":3000000000,\"id\":\"future\","
                       "\"objects\":[{\"id\":\"x\",\"type\":\"future-shape\"}]}";
  for (guint i = 0; i < G_N_ELEMENTS(cases); i++) {
    g_autofree char *path = g_strdup_printf("%s/drawing-%u.ldv.json", dir, i);
    g_autofree char *slot = g_strconcat(path, cases[i].slot, NULL);
    g_autofree char *archive = g_strconcat(path, ".bak.preserved", NULL);
    g_autofree char *before = document(cases[i].before, "Before save");
    g_autofree char *after = document(cases[i].after, "After save");
    g_autoptr(GError) error = NULL;
    g_assert_true(g_file_set_contents(path, before, -1, NULL));
    g_assert_true(g_file_set_contents(slot, future, -1, NULL));
    g_assert_true(doc_write_snapshot(path, after, &error));
    g_assert_no_error(error);
    expect_contents(path, after);
    expect_contents(slot, future);
    expect_contents(archive, before);
  }
  remove_tree(dir);
}

static void rotation_archives_displaced_drawing(void) {
  g_autofree char *dir = root();
  g_autofree char *path = g_build_filename(dir, "drawing.ldv.json", NULL);
  g_autofree char *slot = g_strconcat(path, ".v6.bak", NULL);
  g_autofree char *archive = g_strconcat(path, ".bak.preserved", NULL);
  g_autofree char *before = document(6, "Before save");
  g_autofree char *after = document(6, "After save");
  const char *displaced = "{\"version\":6,\"id\":\"other\",\"objects\":[]}";
  g_assert_true(g_file_set_contents(path, before, -1, NULL));
  g_assert_true(g_file_set_contents(slot, displaced, -1, NULL));
  g_assert_true(doc_write_snapshot(path, after, NULL));
  expect_contents(path, after);
  expect_contents(slot, before);
  expect_contents(archive, displaced);
  remove_tree(dir);
}

int main(int argc, char **argv) {
  g_test_init(&argc, &argv, NULL);
  g_test_add_func("/io/backup-formats-upgrades", backups);
  g_test_add_func("/io/html-backup", html_backup);
  g_test_add_func("/io/export-aliases", export_aliases);
  g_test_add_func("/io/pinned-concurrent", pinned_and_concurrent);
  g_test_add_func("/io/injected-failures", failures);
  g_test_add_func("/io/recovery-retry-save-as", recovery);
  g_test_add_func("/io/directory-creation-retry", directory_creation);
  g_test_add_func("/io/draft-ownership-and-promotion",
                  draft_ownership_and_promotion);
  g_test_add_func("/io/draft-fifo-nonblocking", draft_fifo_nonblocking);
  g_test_add_func("/io/draft-replacement-during-cleanup",
                  draft_replacement_during_cleanup);
  g_test_add_func("/io/draft-preclaim-identity", draft_preclaim_identity);
  g_test_add_func("/io/draft-rollback-recovery", draft_rollback_recovery);
  g_test_add_func("/io/format6-upgrade-backup-and-future-version-guard",
                  format6_upgrade_backup_and_future_version_guard);
  g_test_add_func("/io/recovery-prefers-newest-revision-and-preserves-bytes",
                  recovery_prefers_newest_revision_and_preserves_bytes);
  g_test_add_func("/io/save-as-identity-and-version-range",
                  save_as_identity_and_version_range);
  g_test_add_func("/io/recovery-validates-and-preserves-distinct-bak",
                  recovery_validates_and_preserves_distinct_bak);
  g_test_add_func("/io/recovery-archive-never-replaces",
                  recovery_archive_never_replaces);
  g_test_add_func("/io/rotation-preserves-newer-format-backups",
                  rotation_preserves_newer_format_backups);
  g_test_add_func("/io/rotation-archives-displaced-drawing",
                  rotation_archives_displaced_drawing);
  return g_test_run();
}
