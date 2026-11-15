#include "ld.h"
#include <errno.h>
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
  g_assert_false(doc_is_owned_draft(legacy, NULL));
  g_assert_true(doc_remove_owned_draft(legacy, NULL, NULL, NULL));
  expect_exists(legacy, TRUE);
  expect_exists(legacy_bak, TRUE);

  char *outside = g_build_filename(external, "untitled-outside.ldv.json", NULL);
  g_assert_true(g_file_set_contents(
      outside, "{\"version\":5,\"id\":\"out-1\",\"objects\":[]}", -1, NULL));
  g_assert_false(doc_is_owned_draft(outside, NULL));
  g_assert_true(doc_remove_owned_draft(outside, NULL, NULL, NULL));
  expect_exists(outside, TRUE);

  char *symlink_draft = g_build_filename(drawings, "untitled-link.ldv.json", NULL);
  g_assert_cmpint(symlink(draft_path, symlink_draft), ==, 0);
  g_assert_false(doc_is_owned_draft(symlink_draft, NULL));
  g_assert_true(doc_remove_owned_draft(symlink_draft, NULL, NULL, NULL));
  expect_exists(symlink_draft, TRUE);
  expect_exists(draft_path, TRUE);
  g_unlink(symlink_draft);
  g_free(symlink_draft);

  /* Hardlink alias increases st_nlink > 1, so alias-bearing draft is preserved. */
  char *hardlink = g_build_filename(external, "hard-alias.ldv.json", NULL);
  g_assert_cmpint(link(draft_path, hardlink), ==, 0);
  g_assert_false(doc_is_owned_draft(draft_path, orig_id));
  g_assert_true(doc_remove_owned_draft(draft_path, orig_id, NULL, NULL));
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
  g_assert_true(doc_remove_owned_draft(draft_path, orig_id, NULL, NULL));
  expect_exists(draft_path, TRUE);
  expect_exists(draft_marker, TRUE);
  g_assert_true(g_file_set_contents(draft_path, saved_draft_bytes, -1, NULL));
  g_free(saved_draft_bytes);

  /* Same-path protection never unlinks when dest == source. */
  g_assert_true(doc_remove_owned_draft(draft_path, orig_id, draft_path, NULL));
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
  GError *err = NULL;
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
  return g_test_run();
}
