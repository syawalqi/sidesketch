#include "ld.h"

static gboolean write_snapshot_parts(const char *path, GPtrArray *parts,
                                     gboolean preserve_backup, GError **error) {
  FileTarget *target = file_target_open(path, NULL, error);
  if (!target)
    return FALSE;
  gboolean ok = TRUE;
  for (guint i = 0; ok && i < parts->len; i++) {
    gsize length;
    const void *data = g_bytes_get_data(g_ptr_array_index(parts, i), &length);
    ok = file_target_write(target, data, length, error);
  }
  char *old = NULL;
  gsize length = 0;
  if (ok && !preserve_backup)
    ok = file_target_read(target, LD_MAX_DOCUMENT, &old, &length, error);
  if (ok && old && strlen(old) == length) {
    JsonNode *metadata = json_parse_metadata(old, NULL, NULL);
    if (metadata && JSON_NODE_HOLDS_OBJECT(metadata)) {
      JsonObject *o = json_node_get_object(metadata);
      double version = jnum(o, "version", 0);
      JsonNode *objects = json_object_has_member(o, "objects")
                              ? json_object_get_member(o, "objects")
                              : NULL;
      if (version >= 1 && version <= 4 && floor(version) == version &&
          objects && JSON_NODE_HOLDS_ARRAY(objects)) {
        FileTarget *backup = file_target_sibling(target, ".bak", error);
        ok = backup && file_target_write(backup, old, length, error) &&
             file_target_commit(backup, error);
        file_target_free(backup);
        if (!ok)
          g_prefix_error(error, "Drawing not replaced; backup update failed: ");
      }
    }
    if (metadata)
      json_node_free(metadata);
  }
  g_free(old);
  if (ok)
    ok = file_target_commit(target, error);
  file_target_free(target);
  return ok;
}
gboolean doc_write_snapshot(const char *path, const char *data,
                            GError **error) {
  GPtrArray *parts =
      g_ptr_array_new_with_free_func((GDestroyNotify)g_bytes_unref);
  g_ptr_array_add(parts, g_bytes_new_static(data, strlen(data)));
  gboolean ok = write_snapshot_parts(path, parts, FALSE, error);
  g_ptr_array_unref(parts);
  return ok;
}
gboolean doc_write_segments(const char *path, DocSnapshot *snapshot,
                            GError **error) {
  return write_snapshot_parts(path, snapshot->parts, snapshot->preserve_backup,
                              error);
}
gboolean doc_save(Doc *d, GError **error) {
  if (!d->path)
    return fail(error, "No document path");
  DocSnapshot *snapshot = doc_snapshot(d, error);
  if (!snapshot)
    return FALSE;
  gboolean ok = doc_write_segments(d->path, snapshot, error);
  doc_snapshot_free(snapshot);
  if (ok) {
    d->dirty = FALSE;
    d->preserve_backup = FALSE;
  }
  return ok;
}
Doc *doc_recover(const char *path, gboolean *saved, GError **error) {
  *saved = FALSE;
  char *backup = g_strconcat(path, ".bak", NULL);
  Doc *d = doc_new("Recovered drawing");
  gboolean loaded = doc_load(d, backup, error);
  g_free(backup);
  if (!loaded || !doc_lock(d, path, error)) {
    doc_free(d);
    return NULL;
  }
  /* A damaged source must never replace the backup we just validated. Keep
   * this policy on failed writes and on snapshots queued for later retries. */
  d->dirty = TRUE;
  d->preserve_backup = TRUE;
  *saved = doc_save(d, error);
  return d;
}
