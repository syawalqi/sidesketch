#include "ld.h"
#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <stdio.h>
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

#ifdef SIDESKETCH_TEST_IO
static DraftCleanupTestHook cleanup_test_hook = NULL;
static gpointer cleanup_test_user_data = NULL;

void doc_cleanup_set_test_hook(DraftCleanupTestHook hook, gpointer user_data) {
  cleanup_test_hook = hook;
  cleanup_test_user_data = user_data;
}

static void invoke_cleanup_hook(const char *stage, const char *dir_path,
                                const char *target_name) {
  if (cleanup_test_hook)
    cleanup_test_hook(stage, dir_path, target_name, cleanup_test_user_data);
}
#else
static void invoke_cleanup_hook(const char *stage, const char *dir_path,
                                const char *target_name) {
  (void)stage;
  (void)dir_path;
  (void)target_name;
}
#endif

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

/* Open non-blockingly so named pipes or special devices cannot stall callers,
 * then verify regular single-link file identity via fstat before reading. */
static gboolean openat_verified_regular_bytes(int dir_fd, const char *name,
                                              gsize max_bytes, int *out_fd,
                                              struct stat *out_st,
                                              char **out_data,
                                              int *out_errno) {
  int fd = openat(dir_fd, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) {
    if (out_errno)
      *out_errno = errno;
    return FALSE;
  }
  struct stat st;
  if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_nlink != 1 ||
      st.st_size < 0 || (guint64)st.st_size > max_bytes) {
    if (out_errno)
      *out_errno = EINVAL;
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
      if (out_errno)
        *out_errno = errno;
      g_free(buf);
      close(fd);
      return FALSE;
    }
    if (n == 0)
      break;
    total += (gsize)n;
  }
  if (total > max_bytes || total == 0) {
    if (out_errno)
      *out_errno = EINVAL;
    g_free(buf);
    close(fd);
    return FALSE;
  }
  buf[total] = '\0';
  if (strlen(buf) != total) {
    if (out_errno)
      *out_errno = EINVAL;
    g_free(buf);
    close(fd);
    return FALSE;
  }
  if (out_st)
    *out_st = st;
  if (out_fd)
    *out_fd = fd;
  else
    close(fd);
  *out_data = buf;
  return TRUE;
}

static gboolean same_stat_identity(const struct stat *a, const struct stat *b) {
  return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

static gboolean read_document_id_at(int dir_fd, const char *name,
                                    const struct stat *forbidden_st,
                                    int *out_fd, struct stat *out_st,
                                    char **out_id, int *out_errno) {
  char *text = NULL;
  int fd = -1;
  struct stat st;
  if (!openat_verified_regular_bytes(dir_fd, name, LD_MAX_DOCUMENT, &fd, &st,
                                     &text, out_errno))
    return FALSE;
  if (forbidden_st && same_stat_identity(&st, forbidden_st)) {
    close(fd);
    g_free(text);
    if (out_errno)
      *out_errno = EINVAL;
    return FALSE;
  }
  JsonNode *meta = json_parse_metadata(text, NULL, NULL);
  g_free(text);
  if (!meta || !JSON_NODE_HOLDS_OBJECT(meta)) {
    if (meta)
      json_node_free(meta);
    close(fd);
    if (out_errno)
      *out_errno = EINVAL;
    return FALSE;
  }
  const char *id = jstr(json_node_get_object(meta), "id", NULL);
  gboolean ok = id && *id != '\0';
  if (ok && out_id)
    *out_id = g_strdup(id);
  json_node_free(meta);
  if (!ok) {
    close(fd);
    if (out_errno)
      *out_errno = EINVAL;
    return FALSE;
  }
  if (out_st)
    *out_st = st;
  if (out_fd)
    *out_fd = fd;
  else
    close(fd);
  return TRUE;
}

static gboolean verify_marker_at(int dir_fd, const char *marker_name,
                                 const char *expected_filename,
                                 const char *expected_doc_id, int *out_fd,
                                 struct stat *out_st, char **out_doc_id) {
  char *marker_text = NULL;
  int fd = -1;
  struct stat st;
  if (!openat_verified_regular_bytes(dir_fd, marker_name,
                                     DRAFT_MARKER_MAX_BYTES, &fd, &st,
                                     &marker_text, NULL))
    return FALSE;

  JsonNode *marker = json_parse(marker_text, NULL);
  g_free(marker_text);
  if (!marker || !JSON_NODE_HOLDS_OBJECT(marker)) {
    if (marker)
      json_node_free(marker);
    close(fd);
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
  gboolean valid = valid_ver && kind && !strcmp(kind, DRAFT_MARKER_KIND) &&
                   doc_id && *doc_id && fname && *fname &&
                   !strchr(fname, '/') && strcmp(fname, ".") != 0 &&
                   strcmp(fname, "..") != 0 &&
                   !strcmp(fname, expected_filename) &&
                   (!expected_doc_id || !strcmp(doc_id, expected_doc_id));
  if (!valid) {
    json_node_free(marker);
    close(fd);
    return FALSE;
  }
  if (out_doc_id)
    *out_doc_id = g_strdup(doc_id);
  json_node_free(marker);
  if (out_st)
    *out_st = st;
  if (out_fd)
    *out_fd = fd;
  else
    close(fd);
  return TRUE;
}

static gboolean verify_owned_draft_at(int dir_fd, const char *base,
                                      const char *expected_doc_id,
                                      const struct stat *dest_st,
                                      char **out_doc_id) {
  char *marker_name = draft_marker_path(base);
  char *doc_id = NULL;
  gboolean ok =
      verify_marker_at(dir_fd, marker_name, base, expected_doc_id, NULL, NULL,
                       &doc_id);
  g_free(marker_name);
  if (!ok) {
    g_free(doc_id);
    return FALSE;
  }

  char *file_id = NULL;
  ok = read_document_id_at(dir_fd, base, dest_st, NULL, NULL, &file_id, NULL) &&
       !strcmp(file_id, doc_id);
  g_free(file_id);
  if (!ok) {
    g_free(doc_id);
    return FALSE;
  }
  if (out_doc_id)
    *out_doc_id = doc_id;
  else
    g_free(doc_id);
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
  if (!path_in_internal_drawings_dir(path))
    return FALSE;
  char *parent = g_path_get_dirname(path);
  char *base = g_path_get_basename(path);
  int dir_fd = open(parent, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  g_free(parent);
  if (dir_fd < 0) {
    g_free(base);
    return FALSE;
  }
  gboolean ok =
      strcmp(base, ".") != 0 && strcmp(base, "..") != 0 && !strchr(base, '/') &&
      verify_owned_draft_at(dir_fd, base, expected_doc_id, NULL, NULL);
  close(dir_fd);
  g_free(base);
  return ok;
}

static gboolean claim_dir_entry(int dir_fd, const char *orig_name,
                                char **out_claim, int *out_errno,
                                GError **error) {
  for (int i = 0; i < 32; i++) {
    char *uuid = g_uuid_string_random();
    char *tmp = g_strdup_printf(".sidesketch-claim-%s", uuid);
    g_free(uuid);
    if (renameat2(dir_fd, orig_name, dir_fd, tmp, RENAME_NOREPLACE) == 0) {
      *out_claim = tmp;
      if (out_errno)
        *out_errno = 0;
      return TRUE;
    }
    int saved = errno;
    g_free(tmp);
    if (saved == EEXIST)
      continue;
    if (out_errno)
      *out_errno = saved;
    return fail(error, "Cannot claim %s for removal: %s", orig_name,
                g_strerror(saved));
  }
  if (out_errno)
    *out_errno = EEXIST;
  return fail(error, "Cannot allocate unique claim name for %s", orig_name);
}

static void restore_claim(int dir_fd, char **claim_name, const char *orig_name) {
  if (!*claim_name)
    return;
  /* RENAME_NOREPLACE ensures a newer file at orig_name is never clobbered. */
  if (renameat2(dir_fd, *claim_name, dir_fd, orig_name, RENAME_NOREPLACE) == 0)
    g_clear_pointer(claim_name, g_free);
  else
    g_clear_pointer(claim_name, g_free);
}

static gboolean stat_matches_at(int dir_fd, const char *name,
                                const struct stat *expected_st) {
  struct stat st;
  return fstatat(dir_fd, name, &st, AT_SYMLINK_NOFOLLOW) == 0 &&
         same_stat_identity(&st, expected_st) && st.st_nlink == 1;
}

gboolean doc_remove_owned_draft(const char *path, const char *expected_doc_id,
                                const char *dest_path, GError **error) {
  if (!path_in_internal_drawings_dir(path))
    return fail(error, "Path is not an internal draft");
  char *parent = g_path_get_dirname(path);
  char *base = g_path_get_basename(path);
  if (!*base || !strcmp(base, ".") || !strcmp(base, "..") || strchr(base, '/')) {
    g_free(parent);
    g_free(base);
    return fail(error, "Invalid draft filename");
  }

  int dir_fd = open(parent, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (dir_fd < 0) {
    int saved = errno;
    g_free(parent);
    g_free(base);
    return fail(error, "Cannot open internal drawings directory: %s",
                g_strerror(saved));
  }

  struct stat dest_st = {0}, dest_bak_st = {0};
  const struct stat *dest_st_ptr = NULL;
  const struct stat *dest_bak_st_ptr = NULL;
  if (dest_path && *dest_path) {
    if (g_lstat(dest_path, &dest_st) == 0)
      dest_st_ptr = &dest_st;
    char *dest_bak = g_strconcat(dest_path, ".bak", NULL);
    if (g_lstat(dest_bak, &dest_bak_st) == 0)
      dest_bak_st_ptr = &dest_bak_st;
    g_free(dest_bak);
  }

  char *doc_id = NULL;
  if (!verify_owned_draft_at(dir_fd, base, expected_doc_id, dest_st_ptr,
                             &doc_id)) {
    close(dir_fd);
    g_free(parent);
    g_free(base);
    return fail(error, "Previous draft could not be verified for removal");
  }

  char *marker_name = draft_marker_path(base);
  char *bak_name = g_strconcat(base, ".bak", NULL);
  char *bak_id = NULL;
  gboolean expect_bak = read_document_id_at(dir_fd, bak_name, dest_bak_st_ptr,
                                            NULL, NULL, &bak_id, NULL) &&
                        !strcmp(bak_id, doc_id);
  g_free(bak_id);

  invoke_cleanup_hook("before-claim", parent, base);

  char *claim_marker = NULL, *claim_draft = NULL, *claim_bak = NULL;
  int claim_err = 0;
  gboolean ok = claim_dir_entry(dir_fd, marker_name, &claim_marker, &claim_err,
                                error) &&
                claim_dir_entry(dir_fd, base, &claim_draft, &claim_err, error);
  if (ok && expect_bak) {
    GError *bak_claim_err = NULL;
    if (!claim_dir_entry(dir_fd, bak_name, &claim_bak, &claim_err,
                         &bak_claim_err)) {
      if (claim_err == ENOENT) {
        g_clear_error(&bak_claim_err);
      } else {
        g_propagate_error(error, bak_claim_err);
        ok = FALSE;
      }
    }
  }
  if (!ok) {
    restore_claim(dir_fd, &claim_bak, bak_name);
    restore_claim(dir_fd, &claim_draft, base);
    restore_claim(dir_fd, &claim_marker, marker_name);
    close(dir_fd);
    g_free(doc_id);
    g_free(bak_name);
    g_free(marker_name);
    g_free(parent);
    g_free(base);
    return FALSE;
  }

  int marker_fd = -1, draft_fd = -1, bak_fd = -1;
  struct stat marker_st = {0}, draft_st = {0}, bak_st = {0};
  char *claimed_doc_id = NULL, *claimed_draft_id = NULL, *claimed_bak_id = NULL;
  gboolean verified =
      verify_marker_at(dir_fd, claim_marker, base, doc_id, &marker_fd,
                       &marker_st, &claimed_doc_id) &&
      read_document_id_at(dir_fd, claim_draft, dest_st_ptr, &draft_fd,
                          &draft_st, &claimed_draft_id, NULL) &&
      !strcmp(claimed_draft_id, doc_id) &&
      (!claim_bak ||
       (read_document_id_at(dir_fd, claim_bak, dest_bak_st_ptr, &bak_fd,
                            &bak_st, &claimed_bak_id, NULL) &&
        !strcmp(claimed_bak_id, doc_id)));
  g_free(claimed_doc_id);
  g_free(claimed_draft_id);
  g_free(claimed_bak_id);

  if (!verified) {
    if (bak_fd >= 0)
      close(bak_fd);
    if (draft_fd >= 0)
      close(draft_fd);
    if (marker_fd >= 0)
      close(marker_fd);
    restore_claim(dir_fd, &claim_bak, bak_name);
    restore_claim(dir_fd, &claim_draft, base);
    restore_claim(dir_fd, &claim_marker, marker_name);
    close(dir_fd);
    g_free(doc_id);
    g_free(bak_name);
    g_free(marker_name);
    g_free(parent);
    g_free(base);
    return fail(error, "Previous draft changed during cleanup");
  }

  invoke_cleanup_hook("before-unlink", parent, claim_draft);

  gboolean same_inodes =
      (!claim_bak || stat_matches_at(dir_fd, claim_bak, &bak_st)) &&
      stat_matches_at(dir_fd, claim_draft, &draft_st) &&
      stat_matches_at(dir_fd, claim_marker, &marker_st);
  if (!same_inodes) {
    if (bak_fd >= 0)
      close(bak_fd);
    if (draft_fd >= 0)
      close(draft_fd);
    if (marker_fd >= 0)
      close(marker_fd);
    restore_claim(dir_fd, &claim_bak, bak_name);
    restore_claim(dir_fd, &claim_draft, base);
    restore_claim(dir_fd, &claim_marker, marker_name);
    close(dir_fd);
    g_free(doc_id);
    g_free(bak_name);
    g_free(marker_name);
    g_free(parent);
    g_free(base);
    return fail(error, "Previous draft claim changed before removal");
  }

  gboolean unlinked = TRUE;
  if (claim_bak && unlinkat(dir_fd, claim_bak, 0) < 0 && errno != ENOENT) {
    unlinked = fail(error, "Cannot remove draft backup: %s", g_strerror(errno));
  }
  if (unlinked && unlinkat(dir_fd, claim_draft, 0) < 0 && errno != ENOENT) {
    unlinked = fail(error, "Cannot remove previous draft: %s", g_strerror(errno));
  }
  if (unlinked && unlinkat(dir_fd, claim_marker, 0) < 0 && errno != ENOENT) {
    unlinked = fail(error, "Cannot remove draft marker: %s", g_strerror(errno));
  }

  if (bak_fd >= 0)
    close(bak_fd);
  if (draft_fd >= 0)
    close(draft_fd);
  if (marker_fd >= 0)
    close(marker_fd);

  if (!unlinked) {
    restore_claim(dir_fd, &claim_bak, bak_name);
    restore_claim(dir_fd, &claim_draft, base);
    restore_claim(dir_fd, &claim_marker, marker_name);
  }
  g_free(claim_bak);
  g_free(claim_draft);
  g_free(claim_marker);
  close(dir_fd);
  g_free(doc_id);
  g_free(bak_name);
  g_free(marker_name);
  g_free(parent);
  g_free(base);
  return unlinked;
}
