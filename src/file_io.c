#include "ld.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

struct FileTarget {
  int directory, fd, source_directory;
  char *name, *temporary, *source_name;
};
#ifdef SIDESKETCH_TEST_IO
typedef struct {
  FileIOStage stage;
  guint remaining;
} Fault;
static GPrivate fault = G_PRIVATE_INIT(g_free);
void file_io_test_fail(FileIOStage stage, guint remaining) {
  Fault *f = g_new(Fault, 1);
  *f = (Fault){stage, remaining};
  g_private_replace(&fault, f);
}
void file_io_test_reset(void) { g_private_replace(&fault, NULL); }
static gboolean injected(FileIOStage stage) {
  Fault *f = g_private_get(&fault);
  if (!f || f->stage != stage)
    return FALSE;
  if (f->remaining) {
    f->remaining--;
    return FALSE;
  }
  g_private_replace(&fault, NULL);
  errno = EIO;
  return TRUE;
}
#else
#define injected(stage) FALSE
#endif
static gboolean sync_directory(int fd, GError **error) {
  if (fd < 0)
    return fail(error, "Cannot sync an unopened directory");
  if (injected(IO_DIRECTORY_SYNC) || fsync(fd) < 0)
    return fail(error, "Cannot sync directory: %s", g_strerror(errno));
  return TRUE;
}
gboolean file_make_parents(const char *path, GError **error) {
  struct stat st;
  if (stat(path, &st) == 0) {
    if (!S_ISDIR(st.st_mode))
      return fail(error, "Save parent is not a directory");
    char *parent = g_path_get_dirname(path);
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    int parent_fd = open(parent, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    g_free(parent);
    gboolean ok;
    if (fd < 0 || parent_fd < 0)
      ok = fail(error, "Cannot open save directory: %s", g_strerror(errno));
    else
      ok = sync_directory(fd, error) && sync_directory(parent_fd, error);
    if (fd >= 0)
      close(fd);
    if (parent_fd >= 0)
      close(parent_fd);
    return ok;
  }
  if (errno != ENOENT)
    return fail(error, "Cannot inspect save directory: %s", g_strerror(errno));
  char *parent = g_path_get_dirname(path);
  if (!strcmp(parent, path)) {
    g_free(parent);
    return fail(error, "Cannot create save directory");
  }
  gboolean ok = file_make_parents(parent, error);
  if (ok && mkdir(path, 0700) < 0 && errno != EEXIST)
    ok = fail(error, "Cannot create save directory: %s", g_strerror(errno));
  int directory = ok ? open(parent, O_RDONLY | O_DIRECTORY | O_CLOEXEC) : -1;
  if (ok && directory < 0)
    ok = fail(error, "Cannot open save directory: %s", g_strerror(errno));
  if (ok)
    ok = sync_directory(directory, error);
  if (directory >= 0)
    close(directory);
  g_free(parent);
  return ok;
}
static int open_parent(const char *path, char **name, GError **error) {
  char *dir = g_path_get_dirname(path);
  *name = g_path_get_basename(path);
  int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  g_free(dir);
  if (fd < 0)
    fail(error, "Cannot open destination directory: %s", g_strerror(errno));
  else if (!strcmp(*name, ".") || !strcmp(*name, "..") || !**name) {
    close(fd);
    fd = -1;
    fail(error, "Destination must be a file");
  }
  return fd;
}
static gboolean protected_target(FileTarget *t, GError **error) {
  if (t->source_directory < 0)
    return TRUE;
  struct stat source_dir, target_dir, source, target;
  if (fstat(t->source_directory, &source_dir) < 0 ||
      fstat(t->directory, &target_dir) < 0)
    return fail(error, "Cannot verify export file identity: %s",
                g_strerror(errno));
  gboolean same = source_dir.st_dev == target_dir.st_dev &&
                  source_dir.st_ino == target_dir.st_ino &&
                  !strcmp(t->source_name, t->name);
  gboolean has_source =
      fstatat(t->source_directory, t->source_name, &source, 0) == 0;
  if (!has_source && errno != ENOENT)
    return fail(error, "Cannot verify editable file: %s", g_strerror(errno));
  gboolean has_target = fstatat(t->directory, t->name, &target, 0) == 0;
  if (!has_target && errno != ENOENT)
    return fail(error, "Cannot verify export destination: %s",
                g_strerror(errno));
  if (has_source && has_target)
    same |= source.st_dev == target.st_dev && source.st_ino == target.st_ino;
  return !same || fail(error, "Export must not overwrite the editable drawing");
}
static gboolean create_temporary(FileTarget *t, GError **error) {
  for (int i = 0; i < 8; i++) {
    char *id = g_uuid_string_random();
    g_free(t->temporary);
    t->temporary = g_strdup_printf(".sidesketch-%s.tmp", id);
    g_free(id);
    t->fd = openat(t->directory, t->temporary,
                   O_CREAT | O_EXCL | O_NOFOLLOW | O_RDWR | O_CLOEXEC, 0600);
    if (t->fd >= 0)
      return TRUE;
    if (errno != EEXIST)
      break;
  }
  /* Never unlink a name which another writer created. */
  g_clear_pointer(&t->temporary, g_free);
  return fail(error, "Cannot create temporary output: %s", g_strerror(errno));
}
FileTarget *file_target_open(const char *path, const char *protected_path,
                             GError **error) {
  FileTarget *t = g_new0(FileTarget, 1);
  t->directory = t->fd = t->source_directory = -1;
  t->directory = open_parent(path, &t->name, error);
  if (t->directory < 0)
    goto failed;
  if (protected_path && *protected_path) {
    char *resolved = realpath(protected_path, NULL);
    t->source_directory = open_parent(resolved ? resolved : protected_path,
                                      &t->source_name, error);
    free(resolved);
    if (t->source_directory < 0 || !protected_target(t, error))
      goto failed;
  }
  if (create_temporary(t, error))
    return t;
failed:
  file_target_free(t);
  return NULL;
}
FileTarget *file_target_sibling(FileTarget *parent, const char *suffix,
                                GError **error) {
  FileTarget *t = g_new0(FileTarget, 1);
  t->fd = t->source_directory = -1;
  t->directory = fcntl(parent->directory, F_DUPFD_CLOEXEC, 3);
  t->name = g_strconcat(parent->name, suffix, NULL);
  if (t->directory >= 0 && create_temporary(t, error))
    return t;
  if (t->directory < 0)
    fail(error, "Cannot retain backup directory: %s", g_strerror(errno));
  file_target_free(t);
  return NULL;
}
gboolean file_target_read_sibling(FileTarget *parent, const char *suffix,
                                  gsize maximum, char **data, gsize *length,
                                  GError **error) {
  FileTarget view = {0};
  view.directory = parent->directory;
  view.name = g_strconcat(parent->name, suffix, NULL);
  gboolean ok = file_target_read(&view, maximum, data, length, error);
  g_free(view.name);
  return ok;
}
gboolean file_target_sibling_mtime(FileTarget *parent, const char *suffix,
                                   gint64 *out_sec, gint64 *out_nsec) {
  *out_sec = 0;
  *out_nsec = 0;
  char *name = g_strconcat(parent->name, suffix, NULL);
  struct stat st;
  gboolean ok =
      fstatat(parent->directory, name, &st, 0) == 0 && S_ISREG(st.st_mode);
  if (ok) {
    *out_sec = (gint64)st.st_mtim.tv_sec;
    *out_nsec = (gint64)st.st_mtim.tv_nsec;
  }
  g_free(name);
  return ok;
}
gboolean file_target_unlink_sibling(FileTarget *parent, const char *suffix,
                                    GError **error) {
  char *name = g_strconcat(parent->name, suffix, NULL);
  gboolean ok = TRUE;
  if (unlinkat(parent->directory, name, 0) < 0) {
    if (errno != ENOENT)
      ok = fail(error, "Cannot remove legacy backup '%s': %s", name,
                g_strerror(errno));
  } else {
    ok = sync_directory(parent->directory, error);
  }
  g_free(name);
  return ok;
}
int file_target_fd(FileTarget *target) { return target->fd; }
gboolean file_target_write(FileTarget *t, const void *bytes, gsize size,
                           GError **error) {
  const char *data = bytes;
  while (size) {
    ssize_t n = injected(IO_WRITE) ? -1 : write(t->fd, data, size);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      return fail(error, "Cannot write output: %s", g_strerror(errno));
    data += n;
    size -= n;
  }
  return TRUE;
}
gboolean file_target_read(FileTarget *t, gsize maximum, char **data,
                          gsize *length, GError **error) {
  *data = NULL;
  *length = 0;
  int fd = openat(t->directory, t->name, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
  if (fd < 0)
    return errno == ENOENT ||
           fail(error, "Cannot read previous save: %s", g_strerror(errno));
  struct stat st;
  if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
      (guint64)st.st_size > maximum) {
    close(fd);
    return fail(error,
                "Previous save is not a regular file within the size limit");
  }
  GByteArray *bytes = g_byte_array_new();
  gboolean ok = TRUE;
  for (;;) {
    char buffer[16384];
    ssize_t n = read(fd, buffer, sizeof buffer);
    if (n < 0 && errno == EINTR)
      continue;
    if (n < 0) {
      ok = fail(error, "Cannot read previous save: %s", g_strerror(errno));
      break;
    }
    if (!n)
      break;
    if (bytes->len + (gsize)n > maximum) {
      ok = fail(error, "Previous save exceeds its size limit");
      break;
    }
    g_byte_array_append(bytes, (guint8 *)buffer, n);
  }
  close(fd);
  if (ok) {
    *length = bytes->len;
    g_byte_array_append(bytes, (const guint8 *)"", 1);
    *data = (char *)g_byte_array_free(bytes, FALSE);
  } else
    g_byte_array_unref(bytes);
  return ok;
}
static gboolean publish_unique(FileTarget *t) {
  if (renameat2(t->directory, t->temporary, t->directory, t->name,
                RENAME_NOREPLACE) == 0)
    return TRUE;
  for (guint number = 2; errno == EEXIST && number != 0; number++) {
    char *name = g_strdup_printf("%s-%u", t->name, number);
    int rc = renameat2(t->directory, t->temporary, t->directory, name,
                       RENAME_NOREPLACE);
    int saved_errno = errno;
    g_free(name);
    if (rc == 0)
      return TRUE;
    errno = saved_errno;
  }
  return FALSE;
}
static gboolean commit_target(FileTarget *t, gboolean unique, GError **error) {
  if (t->fd < 0)
    return fail(error, "Output is not open for commit");
  if (!protected_target(t, error))
    return FALSE;
  if (injected(IO_FILE_SYNC) || fsync(t->fd) < 0)
    return fail(error, "Cannot sync output: %s", g_strerror(errno));
  int fd = t->fd;
  t->fd = -1;
  if (close(fd) < 0)
    return fail(error, "Cannot close output: %s", g_strerror(errno));
  if (injected(IO_RENAME) ||
      !(unique ? publish_unique(t)
               : renameat(t->directory, t->temporary, t->directory, t->name) == 0))
    return fail(error, "Cannot replace output: %s", g_strerror(errno));
  g_clear_pointer(&t->temporary, g_free);
  GError *local = NULL;
  if (!sync_directory(t->directory, &local)) {
    fail(error, "Output was replaced, but durability is uncertain: %s",
         local->message);
    g_clear_error(&local);
    return FALSE;
  }
  return TRUE;
}
gboolean file_target_commit(FileTarget *t, GError **error) {
  return commit_target(t, FALSE, error);
}
gboolean file_target_commit_unique(FileTarget *t, GError **error) {
  return commit_target(t, TRUE, error);
}
void file_target_free(FileTarget *t) {
  if (!t)
    return;
  if (t->fd >= 0)
    close(t->fd);
  if (t->directory >= 0) {
    if (t->temporary)
      unlinkat(t->directory, t->temporary, 0);
    close(t->directory);
  }
  if (t->source_directory >= 0)
    close(t->source_directory);
  g_free(t->name);
  g_free(t->temporary);
  g_free(t->source_name);
  g_free(t);
}
gboolean file_write_contents(const char *path, const char *source,
                             const char *data, gsize length, GError **error) {
  FileTarget *t = file_target_open(path, source, error);
  if (!t)
    return FALSE;
  gboolean ok =
      file_target_write(t, data, length, error) && file_target_commit(t, error);
  file_target_free(t);
  return ok;
}
