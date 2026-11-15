#include "ld.h"
#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <sys/stat.h>
#include <unistd.h>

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
      if (version >= 1 && version <= 5 && floor(version) == version &&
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

#define DRAFT_MARKER_VERSION 1
#define DRAFT_MARKER_KIND "sidesketch-internal-draft"
#define DRAFT_MARKER_MAX_BYTES 4096u

static char *draft_marker_path(const char *path) {
  return g_strconcat(path, ".draft", NULL);
}

static char *internal_drawings_dir(void) {
  const char *xdg = g_getenv("XDG_DATA_HOME");
  const char *base = (xdg && *xdg) ? xdg : g_get_user_data_dir();
  return g_build_filename(base, LD_STORAGE_ID, "drawings", NULL);
}

static gboolean path_in_internal_drawings_dir(const char *path) {
  if (!path || !*path)
    return FALSE;
  char *parent = g_path_get_dirname(path);
  char *canon_parent = g_canonicalize_filename(parent, NULL);
  char *expected = internal_drawings_dir();
  char *canon_expected = g_canonicalize_filename(expected, NULL);
  gboolean inside = !strcmp(canon_parent, canon_expected);
  g_free(canon_expected);
  g_free(expected);
  g_free(canon_parent);
  g_free(parent);
  return inside;
}

static gboolean read_verified_regular_bytes(const char *path, gsize max_bytes,
                                            struct stat *out_st,
                                            char **out_data) {
  int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0)
    return FALSE;
  struct stat st;
  if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_nlink != 1 ||
      st.st_size < 0 || (guint64)st.st_size > max_bytes) {
    close(fd);
    return FALSE;
  }
  gsize cap = (gsize)st.st_size;
  char *buf = g_malloc(cap + 2);
  gsize total = 0;
  while (total <= cap) {
    ssize_t n = read(fd, buf + total, (cap + 1) - total);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      g_free(buf);
      close(fd);
      return FALSE;
    }
    if (n == 0)
      break;
    total += (gsize)n;
  }
  close(fd);
  if (total > max_bytes || total == 0) {
    g_free(buf);
    return FALSE;
  }
  buf[total] = '\0';
  if (strlen(buf) != total) {
    g_free(buf);
    return FALSE;
  }
  if (out_st)
    *out_st = st;
  *out_data = buf;
  return TRUE;
}

static gboolean read_document_id_strict(const char *path, struct stat *out_st,
                                        char **out_id) {
  char *text = NULL;
  if (!read_verified_regular_bytes(path, LD_MAX_DOCUMENT, out_st, &text))
    return FALSE;
  JsonNode *meta = json_parse_metadata(text, NULL, NULL);
  g_free(text);
  if (!meta || !JSON_NODE_HOLDS_OBJECT(meta)) {
    if (meta)
      json_node_free(meta);
    return FALSE;
  }
  const char *id = jstr(json_node_get_object(meta), "id", NULL);
  gboolean ok = id && *id != '\0';
  if (ok && out_id)
    *out_id = g_strdup(id);
  json_node_free(meta);
  return ok;
}

static gboolean verify_owned_draft_internal(const char *path,
                                            const char *expected_doc_id,
                                            const char *dest_path,
                                            char **out_doc_id) {
  if (!path_in_internal_drawings_dir(path))
    return FALSE;
  char *marker_path = draft_marker_path(path);
  char *marker_text = NULL;
  gboolean got_marker = read_verified_regular_bytes(
      marker_path, DRAFT_MARKER_MAX_BYTES, NULL, &marker_text);
  g_free(marker_path);
  if (!got_marker)
    return FALSE;

  JsonNode *marker = json_parse(marker_text, NULL);
  g_free(marker_text);
  if (!marker || !JSON_NODE_HOLDS_OBJECT(marker)) {
    if (marker)
      json_node_free(marker);
    return FALSE;
  }
  JsonObject *mo = json_node_get_object(marker);
  JsonNode *ver_node = json_object_has_member(mo, "version")
                           ? json_object_get_member(mo, "version")
                           : NULL;
  gboolean valid_ver =
      ver_node && JSON_NODE_HOLDS_VALUE(ver_node) &&
      json_node_get_value_type(ver_node) == G_TYPE_INT64 &&
      json_node_get_int(ver_node) == DRAFT_MARKER_VERSION;
  const char *kind = jstr(mo, "kind", NULL);
  const char *doc_id = jstr(mo, "document_id", NULL);
  const char *fname = jstr(mo, "filename", NULL);
  char *base = g_path_get_basename(path);
  gboolean valid = valid_ver && kind && !strcmp(kind, DRAFT_MARKER_KIND) &&
                   doc_id && *doc_id && fname && *fname &&
                   !strchr(fname, '/') && strcmp(fname, ".") != 0 &&
                   strcmp(fname, "..") != 0 && !strcmp(fname, base) &&
                   (!expected_doc_id || !strcmp(doc_id, expected_doc_id));
  g_free(base);
  if (!valid) {
    json_node_free(marker);
    return FALSE;
  }

  struct stat draft_st;
  char *file_id = NULL;
  gboolean match_file = read_document_id_strict(path, &draft_st, &file_id) &&
                        !strcmp(file_id, doc_id);
  g_free(file_id);
  if (!match_file) {
    json_node_free(marker);
    return FALSE;
  }

  if (dest_path && *dest_path) {
    struct stat dest_st;
    if (g_lstat(dest_path, &dest_st) == 0 &&
        dest_st.st_dev == draft_st.st_dev && dest_st.st_ino == draft_st.st_ino) {
      json_node_free(marker);
      return FALSE;
    }
  }

  if (out_doc_id)
    *out_doc_id = g_strdup(doc_id);
  json_node_free(marker);
  return TRUE;
}

gboolean doc_mark_owned_draft(const Doc *d, GError **error) {
  if (!d || !d->path || !d->id || !*d->id)
    return fail(error, "Cannot mark draft without path and document identity");
  if (!path_in_internal_drawings_dir(d->path))
    return fail(error, "Draft path must be in internal drawings directory");
  char *base = g_path_get_basename(d->path);
  JsonNode *node = json_object_node();
  JsonObject *o = json_node_get_object(node);
  json_object_set_int_member(o, "version", DRAFT_MARKER_VERSION);
  json_object_set_string_member(o, "kind", DRAFT_MARKER_KIND);
  json_object_set_string_member(o, "document_id", d->id);
  json_object_set_string_member(o, "filename", base);
  char *text = json_string(node, FALSE);
  json_node_free(node);
  g_free(base);
  char *marker = draft_marker_path(d->path);
  gboolean ok = file_write_contents(marker, NULL, text, strlen(text), error);
  g_free(marker);
  g_free(text);
  return ok;
}

gboolean doc_is_owned_draft(const char *path, const char *expected_doc_id) {
  return verify_owned_draft_internal(path, expected_doc_id, NULL, NULL);
}

gboolean doc_remove_owned_draft(const char *path, const char *expected_doc_id,
                                const char *dest_path, GError **error) {
  char *doc_id = NULL;
  if (!verify_owned_draft_internal(path, expected_doc_id, dest_path, &doc_id))
    return TRUE;

  char *bak = g_strconcat(path, ".bak", NULL);
  char *bak_id = NULL;
  struct stat bak_st;
  gboolean owned_bak = read_document_id_strict(bak, &bak_st, &bak_id) &&
                       !strcmp(bak_id, doc_id);
  g_free(bak_id);
  if (owned_bak && dest_path && *dest_path) {
    char *dest_bak = g_strconcat(dest_path, ".bak", NULL);
    struct stat dest_bak_st;
    if (g_lstat(dest_bak, &dest_bak_st) == 0 &&
        dest_bak_st.st_dev == bak_st.st_dev &&
        dest_bak_st.st_ino == bak_st.st_ino)
      owned_bak = FALSE;
    g_free(dest_bak);
  }
  if (owned_bak && g_unlink(bak) < 0 && errno != ENOENT) {
    int saved_errno = errno;
    g_free(bak);
    g_free(doc_id);
    return fail(error, "Cannot remove draft backup: %s",
                g_strerror(saved_errno));
  }
  g_free(bak);
  g_free(doc_id);

  if (g_unlink(path) < 0 && errno != ENOENT)
    return fail(error, "Cannot remove previous draft: %s", g_strerror(errno));

  char *marker = draft_marker_path(path);
  if (g_unlink(marker) < 0 && errno != ENOENT) {
    int saved_errno = errno;
    g_free(marker);
    return fail(error, "Cannot remove draft marker: %s",
                g_strerror(saved_errno));
  }
  g_free(marker);
  return TRUE;
}
