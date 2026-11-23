#include "ld.h"
#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <limits.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
  gboolean present;
  gint64 sec;
  gint64 nsec;
} FileMtime;

static FileMtime stat_mtime(const char *path) {
  struct stat st;
  if (!path || stat(path, &st) != 0)
    return (FileMtime){0};
  return (FileMtime){TRUE, (gint64)st.st_mtim.tv_sec,
                     (gint64)st.st_mtim.tv_nsec};
}

static FileMtime sibling_mtime(FileTarget *target, const char *suffix) {
  FileMtime m = {0};
  m.present = file_target_sibling_mtime(target, suffix, &m.sec, &m.nsec);
  return m;
}

static int compare_mtime(FileMtime a, FileMtime b) {
  if (a.present != b.present)
    return a.present ? 1 : -1;
  if (a.sec != b.sec)
    return a.sec > b.sec ? 1 : -1;
  if (a.nsec != b.nsec)
    return a.nsec > b.nsec ? 1 : -1;
  return 0;
}

static int parse_snapshot_meta(const char *data, gsize length, char **out_id) {
  if (out_id)
    *out_id = NULL;
  if (!data || strlen(data) != length)
    return 0;
  JsonNode *metadata = json_parse_metadata(data, NULL, NULL);
  int format = 0;
  if (metadata && JSON_NODE_HOLDS_OBJECT(metadata)) {
    JsonObject *o = json_node_get_object(metadata);
    double v = jnum(o, "version", 0);
    JsonNode *objects = json_object_has_member(o, "objects")
                            ? json_object_get_member(o, "objects")
                            : NULL;
    if (isfinite(v) && floor(v) == v && v >= 1 && objects &&
        JSON_NODE_HOLDS_ARRAY(objects)) {
      format = v > (double)INT_MAX ? INT_MAX : (int)v;
      if (out_id)
        *out_id = g_strdup(jstr(o, "id", "document"));
    }
  }
  if (metadata)
    json_node_free(metadata);
  return format;
}

typedef struct {
  char *data;
  gsize length;
  int format; /* Zero unless this reader loaded the drawing. */
  guint64 rev;
  char *id;
  gboolean newer;
} BackupSnapshot;

static void backup_snapshot_clear(BackupSnapshot *snapshot) {
  g_free(snapshot->data);
  g_free(snapshot->id);
}

static void validate_backup(BackupSnapshot *snapshot) {
  if (!snapshot->data || strlen(snapshot->data) != snapshot->length)
    return;
  Doc *probe = doc_new("Backup probe");
  GError *error = NULL;
  if (doc_load_bytes(probe, snapshot->data, snapshot->length, &error)) {
    snapshot->format = probe->format;
    snapshot->rev = probe->rev;
    snapshot->id = g_strdup(probe->id);
  } else
    snapshot->newer = g_error_matches(error, LD_DOC_ERROR,
                                      LD_DOC_ERROR_UNSUPPORTED_VERSION);
  g_clear_error(&error);
  doc_free(probe);
}

/* Decide whether legacy .bak bytes should migrate into `slot` before
 * removing `.bak`. Revision numbers only order snapshots with matching `id`. */
static gboolean should_replace_slot(const BackupSnapshot *legacy,
                                    const BackupSnapshot *slot,
                                    FileMtime leg_mtime, FileMtime slot_mtime,
                                    gboolean wrote_slot,
                                    gboolean preserve_backup,
                                    const char *target_id) {
  if (!slot->format)
    return TRUE;
  if (g_strcmp0(legacy->id, slot->id) == 0)
    return legacy->rev > slot->rev ||
           (!wrote_slot && !preserve_backup && legacy->rev == slot->rev);
  if (wrote_slot)
    return FALSE;
  if (target_id && *target_id) {
    gboolean leg_is_target = g_strcmp0(legacy->id, target_id) == 0;
    gboolean slot_is_target = g_strcmp0(slot->id, target_id) == 0;
    if (leg_is_target != slot_is_target)
      return leg_is_target;
  }
  int mcmp = compare_mtime(leg_mtime, slot_mtime);
  if (mcmp != 0)
    return mcmp > 0;
  return !preserve_backup;
}

static gboolean write_backup(FileTarget *target, const char *suffix,
                             const BackupSnapshot *snapshot,
                             gboolean unique, GError **error) {
  FileTarget *backup = file_target_sibling(target, suffix, error);
  gboolean ok = backup &&
                file_target_write(backup, snapshot->data, snapshot->length,
                                  error) &&
                (unique ? file_target_commit_unique(backup, error)
                        : file_target_commit(backup, error));
  file_target_free(backup);
  if (!ok)
    g_prefix_error(error, "Drawing not replaced; backup update failed: ");
  return ok;
}

static gboolean archive_backup(FileTarget *target,
                               const BackupSnapshot *snapshot, GError **error) {
  return write_backup(target, ".bak.preserved", snapshot, TRUE, error);
}

static gboolean read_backup(FileTarget *target, const char *suffix,
                            BackupSnapshot *snapshot, GError **error) {
  if (!file_target_read_sibling(target, suffix, LD_MAX_DOCUMENT,
                                &snapshot->data, &snapshot->length, error))
    return FALSE;
  validate_backup(snapshot);
  return TRUE;
}

/* Keep a newer-format slot in place. Archive a displaced drawing before
 * reusing its active slot. The document lock serializes active slot updates. */
static gboolean update_backup_slot(FileTarget *target, const char *suffix,
                                   const BackupSnapshot *incoming,
                                   const BackupSnapshot *slot, GError **error) {
  if (slot->newer)
    return archive_backup(target, incoming, error);
  if (slot->format && g_strcmp0(slot->id, incoming->id) != 0 &&
      !archive_backup(target, slot, error))
    return FALSE;
  return write_backup(target, suffix, incoming, FALSE, error);
}

static gboolean rotate_backup(FileTarget *target, const char *suffix,
                               const BackupSnapshot *incoming,
                               gboolean *wrote_slot, GError **error) {
  BackupSnapshot slot = {0};
  if (!file_target_read_sibling(target, suffix, LD_MAX_DOCUMENT, &slot.data,
                                &slot.length, error))
    return FALSE;
  g_autofree char *slot_id = NULL;
  int format = parse_snapshot_meta(slot.data, slot.length, &slot_id);
  slot.newer = format > 6;
  /* Ordinary rotation needs full validation only before archiving a slot
   * whose contents belong to a different drawing. */
  if (format && !slot.newer && g_strcmp0(slot_id, incoming->id) != 0)
    validate_backup(&slot);
  gboolean ok = update_backup_slot(target, suffix, incoming, &slot, error);
  *wrote_slot = ok && !slot.newer;
  backup_snapshot_clear(&slot);
  return ok;
}

static gboolean migrate_or_preserve_legacy_bak(FileTarget *target,
                                               const char *target_id,
                                               gboolean wrote_pre,
                                               gboolean wrote_v6,
                                               gboolean preserve_backup,
                                               GError **error) {
  BackupSnapshot legacy = {0};
  if (!read_backup(target, ".bak", &legacy, error))
    return FALSE;
  if (!legacy.data)
    return TRUE;
  if (legacy.newer) {
    backup_snapshot_clear(&legacy);
    return TRUE;
  }
  gboolean ok = TRUE;
  if (legacy.format) {
    const char *suffix = legacy.format == 6 ? ".v6.bak" : ".pre-v6.bak";
    gboolean wrote_slot = legacy.format == 6 ? wrote_v6 : wrote_pre;
    BackupSnapshot slot = {0};
    ok = read_backup(target, suffix, &slot, error);
    if (ok) {
      if (slot.newer ||
          should_replace_slot(&legacy, &slot, sibling_mtime(target, ".bak"),
                              sibling_mtime(target, suffix), wrote_slot,
                              preserve_backup, target_id))
        ok = update_backup_slot(target, suffix, &legacy, &slot, error);
      else if (g_strcmp0(legacy.id, slot.id) != 0)
        ok = archive_backup(target, &legacy, error);
    }
    backup_snapshot_clear(&slot);
  }
  backup_snapshot_clear(&legacy);
  if (ok)
    ok = file_target_unlink_sibling(target, ".bak", error);
  return ok;
}

static gboolean write_snapshot_parts(const char *path, GPtrArray *parts,
                                     int target_format, const char *target_id,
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
  BackupSnapshot old = {0};
  if (ok && !preserve_backup)
    ok = file_target_read(target, LD_MAX_DOCUMENT, &old.data, &old.length, error);
  validate_backup(&old);
  gboolean wrote_pre = FALSE, wrote_v6 = FALSE;
  if (ok && old.format == 6)
    ok = rotate_backup(target, ".v6.bak", &old, &wrote_v6, error);
  else if (ok && old.format >= 1 && old.format <= 5)
    ok = rotate_backup(target, target_format >= 6 ? ".pre-v6.bak" : ".bak",
                       &old, &wrote_pre, error);
  backup_snapshot_clear(&old);
  if (ok && target_format >= 6) {
    /* Format-6 saves keep backups at .v6.bak and pre-upgrade legacy saves at
     * .pre-v6.bak, and remove any legacy .bak BEFORE committing format 6 so an
     * older 1.0.0-dev reader can never auto-recover a legacy .bak over it. */
    ok = migrate_or_preserve_legacy_bak(target, target_id, wrote_pre,
                                        wrote_v6, preserve_backup, error);
  }
  if (ok)
    ok = file_target_commit(target, error);
  file_target_free(target);
  return ok;
}
gboolean doc_write_snapshot(const char *path, const char *data,
                            GError **error) {
  gsize len = strlen(data);
  char *target_id = NULL;
  int target_format = parse_snapshot_meta(data, len, &target_id);
  if (target_format <= 0)
    target_format = 1;
  GPtrArray *parts =
      g_ptr_array_new_with_free_func((GDestroyNotify)g_bytes_unref);
  g_ptr_array_add(parts, g_bytes_new_static(data, len));
  gboolean ok = write_snapshot_parts(path, parts, target_format, target_id,
                                     FALSE, error);
  g_free(target_id);
  g_ptr_array_unref(parts);
  return ok;
}
gboolean doc_write_segments(const char *path, DocSnapshot *snapshot,
                            GError **error) {
  return write_snapshot_parts(path, snapshot->parts,
                              snapshot->format > 0 ? snapshot->format : 1,
                              snapshot->doc_id, snapshot->preserve_backup,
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
gboolean doc_is_newer_version(const char *path, int *out_version) {
  if (!path || !*path)
    return FALSE;
  gchar *raw = NULL;
  gsize len = 0;
  if (!g_file_get_contents(path, &raw, &len, NULL))
    return FALSE;
  int ver = parse_snapshot_meta(raw, len, NULL);
  g_free(raw);
  if (ver > 6) {
    if (out_version)
      *out_version = ver;
    return TRUE;
  }
  return FALSE;
}
gboolean doc_has_backup(const char *path) {
  if (!path || !*path)
    return FALSE;
  const char *sufs[] = {".v6.bak", ".bak", ".pre-v6.bak"};
  for (guint i = 0; i < G_N_ELEMENTS(sufs); i++) {
    char *p = g_strconcat(path, sufs[i], NULL);
    gboolean found = g_file_test(p, G_FILE_TEST_IS_REGULAR);
    g_free(p);
    if (found)
      return TRUE;
  }
  return FALSE;
}
typedef struct {
  Doc *doc;
  guint slot; /* 0 = .v6.bak, 1 = .bak, 2 = .pre-v6.bak */
  FileMtime mtime;
  FileMtime doc_mtime;
} RecoveryCandidate;

/* Slot recency tie-breaker across different documents: `.pre-v6.bak` is a
 * pre-upgrade tier; `.bak` cannot remain from an earlier document once a
 * format-6 save has replaced it, so `.bak` outranks `.v6.bak` on tie. */
static int cross_doc_slot_rank(guint slot) {
  if (slot == 1)
    return 0; /* .bak */
  if (slot == 0)
    return 1; /* .v6.bak */
  return 2;   /* .pre-v6.bak */
}

static gboolean recovery_candidate_better(const RecoveryCandidate *cand,
                                          const RecoveryCandidate *best) {
  if (!best)
    return TRUE;
  if (g_strcmp0(cand->doc->id, best->doc->id) == 0) {
    if (cand->doc->rev != best->doc->rev)
      return cand->doc->rev > best->doc->rev;
    if (cand->doc->format != best->doc->format)
      return cand->doc->format > best->doc->format;
    return cand->slot < best->slot;
  }
  int mcmp = compare_mtime(cand->doc_mtime, best->doc_mtime);
  if (mcmp != 0)
    return mcmp > 0;
  return cross_doc_slot_rank(cand->slot) < cross_doc_slot_rank(best->slot);
}

Doc *doc_recover(const char *path, gboolean *saved, GError **error) {
  *saved = FALSE;
  int newer = 0;
  if (doc_is_newer_version(path, &newer)) {
    g_set_error(
        error, LD_DOC_ERROR, LD_DOC_ERROR_UNSUPPORTED_VERSION,
        "UNSUPPORTED_VERSION: Refusing recovery because '%s' is a valid "
        "newer format %d drawing; upgrade SideSketch to open it",
        path, newer);
    return NULL;
  }
  Doc *guard = doc_new("Recovery guard");
  if (!doc_lock(guard, path, error)) {
    doc_free(guard);
    return NULL;
  }
  const char *sufs[] = {".v6.bak", ".bak", ".pre-v6.bak"};
  RecoveryCandidate candidates[G_N_ELEMENTS(sufs)] = {0};
  guint count = 0;
  GError *last_err = NULL;
  for (guint i = 0; i < G_N_ELEMENTS(sufs); i++) {
    char *backup = g_strconcat(path, sufs[i], NULL);
    if (!g_file_test(backup, G_FILE_TEST_IS_REGULAR)) {
      g_free(backup);
      continue;
    }
    FileMtime mtime = stat_mtime(backup);
    Doc *cand = doc_new("Recovered drawing");
    GError *cand_err = NULL;
    gboolean loaded = doc_load_unlocked(cand, backup, &cand_err);
    g_free(backup);
    if (loaded) {
      g_clear_error(&cand_err);
      candidates[count++] = (RecoveryCandidate){
          .doc = cand, .slot = i, .mtime = mtime, .doc_mtime = mtime};
    } else {
      g_clear_error(&last_err);
      last_err = cand_err;
      doc_free(cand);
    }
  }
  for (guint i = 0; i < count; i++) {
    for (guint j = 0; j < count; j++) {
      if (g_strcmp0(candidates[i].doc->id, candidates[j].doc->id) == 0 &&
          compare_mtime(candidates[j].mtime, candidates[i].doc_mtime) > 0)
        candidates[i].doc_mtime = candidates[j].mtime;
    }
  }
  int best_idx = -1;
  for (guint i = 0; i < count; i++) {
    if (best_idx < 0 ||
        recovery_candidate_better(&candidates[i], &candidates[best_idx]))
      best_idx = (int)i;
  }
  if (best_idx < 0) {
    doc_free(guard);
    if (last_err)
      g_propagate_error(error, last_err);
    else
      fail(error, "No readable backup found for '%s'", path);
    return NULL;
  }
  Doc *best = candidates[best_idx].doc;
  for (guint i = 0; i < count; i++)
    if ((int)i != best_idx)
      doc_free(candidates[i].doc);
  g_clear_error(&last_err);
  best->lock_fd = guard->lock_fd;
  guard->lock_fd = -1;
  g_free(best->path);
  best->path = g_steal_pointer(&guard->path);
  doc_free(guard);
  /* A damaged source must never replace the backup we just validated. Keep
   * this policy on failed writes and on snapshots queued for later retries. */
  best->dirty = TRUE;
  best->preserve_backup = TRUE;
  *saved = doc_save(best, error);
  return best;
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

/* The original basename remains recoverable even if rollback cannot rename a
 * claim back, or the process exits. .held keeps it out of Home discovery. */
static gboolean claim_name_fits(int dir_fd, const char *name, GError **error) {
  long limit = fpathconf(dir_fd, _PC_NAME_MAX);
  if (limit < 0)
    limit = NAME_MAX;
  gsize length = strlen(".sidesketch-claim-") + 36 + strlen("--") +
                 strlen(name) + strlen(".held");
  return length <= (gsize)limit ||
         fail(error, "Draft filename is too long for safe cleanup: %s", name);
}

static gboolean claim_dir_entry(int dir_fd, const char *orig_name,
                                char **out_claim, GError **error) {
  for (int i = 0; i < 32; i++) {
    char *uuid = g_uuid_string_random();
    char *tmp =
        g_strdup_printf(".sidesketch-claim-%s--%s.held", uuid, orig_name);
    g_free(uuid);
    if (renameat2(dir_fd, orig_name, dir_fd, tmp, RENAME_NOREPLACE) == 0) {
      *out_claim = tmp;
      return TRUE;
    }
    int saved = errno;
    g_free(tmp);
    if (saved == EEXIST)
      continue;
    return fail(error, "Cannot claim %s for removal: %s", orig_name,
                g_strerror(saved));
  }
  return fail(error, "Cannot allocate unique claim name for %s", orig_name);
}

static gboolean restore_claim(int dir_fd, char **claim_name,
                              const char *orig_name, int *saved_errno) {
  if (!*claim_name)
    return TRUE;
  /* A newer file at orig_name must never be clobbered. On failure the caller
   * still owns the claim name and must report its recovery location. */
  if (renameat2(dir_fd, *claim_name, dir_fd, orig_name, RENAME_NOREPLACE) ==
      0) {
    g_clear_pointer(claim_name, g_free);
    return TRUE;
  }
  *saved_errno = errno;
  return FALSE;
}

typedef struct {
  const char *name;
  char *claim;
  int fd;
  struct stat verified;
} DraftCleanupEntry;

static gboolean same_verified_state(const struct stat *a,
                                    const struct stat *b) {
  /* Renaming changes ctime, so compare mtime/size as well as the held inode.
   * Holding the original descriptor prevents inode reuse across verification.
   */
  return same_stat_identity(a, b) && S_ISREG(b->st_mode) && b->st_nlink == 1 &&
         a->st_size == b->st_size && a->st_mtim.tv_sec == b->st_mtim.tv_sec &&
         a->st_mtim.tv_nsec == b->st_mtim.tv_nsec;
}

static gboolean claim_matches_verified(int dir_fd, DraftCleanupEntry *entry) {
  struct stat at_name, at_fd;
  return fstatat(dir_fd, entry->claim, &at_name, AT_SYMLINK_NOFOLLOW) == 0 &&
         fstat(entry->fd, &at_fd) == 0 &&
         same_verified_state(&entry->verified, &at_name) &&
         same_verified_state(&entry->verified, &at_fd);
}

gboolean doc_remove_owned_draft(const char *path, const char *expected_doc_id,
                                const char *dest_path, GError **error) {
  if (!path_in_internal_drawings_dir(path))
    return fail(error, "Path is not an internal draft");
  char *raw_parent = g_path_get_dirname(path);
  char *parent = g_canonicalize_filename(raw_parent, NULL);
  g_free(raw_parent);
  char *base = g_path_get_basename(path);
  if (!*base || !strcmp(base, ".") || !strcmp(base, "..") ||
      strchr(base, '/')) {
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

  struct stat dest_st = {0}, dest_bak_st[3] = {{0}};
  const struct stat *dest_st_ptr = NULL;
  const struct stat *dest_bak_ptrs[3] = {NULL, NULL, NULL};
  const char *bak_sufs[3] = {".bak", ".v6.bak", ".pre-v6.bak"};
  if (dest_path && *dest_path) {
    if (g_lstat(dest_path, &dest_st) == 0)
      dest_st_ptr = &dest_st;
    for (int k = 0; k < 3; k++) {
      char *dest_bak = g_strconcat(dest_path, bak_sufs[k], NULL);
      if (g_lstat(dest_bak, &dest_bak_st[k]) == 0)
        dest_bak_ptrs[k] = &dest_bak_st[k];
      g_free(dest_bak);
    }
  }

  char *marker_name = draft_marker_path(base);
  char *bak_names[3] = {g_strconcat(base, bak_sufs[0], NULL),
                        g_strconcat(base, bak_sufs[1], NULL),
                        g_strconcat(base, bak_sufs[2], NULL)};
  /* Claim marker first, then draft, then matching backups. Delete in reverse. */
  DraftCleanupEntry entries[5] = {{.name = marker_name, .fd = -1},
                                  {.name = base, .fd = -1},
                                  {.name = NULL, .fd = -1},
                                  {.name = NULL, .fd = -1},
                                  {.name = NULL, .fd = -1}};
  char *doc_id = NULL, *draft_id = NULL, *bak_id = NULL;
  GError *local_error = NULL;
  gboolean ok = FALSE;
  guint count = 2;

  if (!verify_marker_at(dir_fd, marker_name, base, expected_doc_id,
                        &entries[0].fd, &entries[0].verified, &doc_id) ||
      !read_document_id_at(dir_fd, base, dest_st_ptr, &entries[1].fd,
                           &entries[1].verified, &draft_id, NULL) ||
      strcmp(draft_id, doc_id)) {
    fail(&local_error, "Previous draft could not be verified for removal");
    goto finish;
  }
  for (int k = 0; k < 3; k++) {
    g_clear_pointer(&bak_id, g_free);
    if (read_document_id_at(dir_fd, bak_names[k], dest_bak_ptrs[k],
                            &entries[count].fd, &entries[count].verified,
                            &bak_id, NULL) &&
        !strcmp(bak_id, doc_id)) {
      entries[count].name = bak_names[k];
      count++;
    } else if (entries[count].fd >= 0) {
      close(entries[count].fd);
      entries[count].fd = -1;
    }
  }

  /* Check every name before performing any rename. Long names fail closed. */
  for (guint i = 0; i < count; i++)
    if (!claim_name_fits(dir_fd, entries[i].name, &local_error))
      goto finish;

  invoke_cleanup_hook("before-claim", parent, base);
  for (guint i = 0; i < count; i++)
    if (!claim_dir_entry(dir_fd, entries[i].name, &entries[i].claim,
                         &local_error))
      goto finish;

  for (guint i = 0; i < count; i++) {
    if (!claim_matches_verified(dir_fd, &entries[i])) {
      fail(&local_error, "Previous draft changed during cleanup");
      goto finish;
    }
  }
  invoke_cleanup_hook("before-unlink", parent, entries[1].claim);
  for (guint i = 0; i < count; i++) {
    if (!claim_matches_verified(dir_fd, &entries[i])) {
      fail(&local_error, "Previous draft claim changed before removal");
      goto finish;
    }
  }

  for (guint i = count; i > 0; i--) {
    DraftCleanupEntry *entry = &entries[i - 1];
    invoke_cleanup_hook("unlink-entry", parent, entry->claim);
    if (!claim_matches_verified(dir_fd, entry)) {
      fail(&local_error, "Previous draft claim changed before removal");
      goto finish;
    }
    if (unlinkat(dir_fd, entry->claim, 0) < 0) {
      fail(&local_error, "Cannot remove %s: %s", entry->name,
           g_strerror(errno));
      goto finish;
    }
    g_clear_pointer(&entry->claim, g_free);
  }
  ok = TRUE;

finish:
  if (!ok) {
    GString *restoration_errors = g_string_new(NULL);
    for (guint i = count; i > 0; i--) {
      DraftCleanupEntry *entry = &entries[i - 1];
      int saved_errno = 0;
      if (!restore_claim(dir_fd, &entry->claim, entry->name, &saved_errno)) {
        char *original = g_build_filename(parent, entry->name, NULL);
        char *retained = g_build_filename(parent, entry->claim, NULL);
        g_string_append_printf(
            restoration_errors,
            "\n\nOriginal: %s\nRecovery file: %s\nCould not restore: %s",
            original, retained, g_strerror(saved_errno));
        g_free(original);
        g_free(retained);
      }
    }
    if (restoration_errors->len) {
      GError *with_recovery = g_error_new(LD_ERROR, 1, "%s%s",
                                          local_error ? local_error->message
                                                      : "Draft cleanup failed",
                                          restoration_errors->str);
      g_clear_error(&local_error);
      local_error = with_recovery;
    }
    g_string_free(restoration_errors, TRUE);
  }
  for (guint i = 0; i < G_N_ELEMENTS(entries); i++) {
    if (entries[i].fd >= 0)
      close(entries[i].fd);
    g_free(entries[i].claim);
  }
  close(dir_fd);
  g_free(doc_id);
  g_free(draft_id);
  g_free(bak_id);
  for (int k = 0; k < 3; k++)
    g_free(bak_names[k]);
  g_free(marker_name);
  g_free(parent);
  g_free(base);
  if (local_error)
    g_propagate_error(error, local_error);
  return ok;
}
