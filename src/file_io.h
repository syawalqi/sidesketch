#pragma once
#include <glib.h>

typedef struct FileTarget FileTarget;
/* Targets pin the parent directory; only their exclusively created temporary
 * file is writable. A protected path is never a valid export destination. */
FileTarget *file_target_open(const char *path, const char *protected_path,
                             GError **error);
FileTarget *file_target_sibling(FileTarget *parent, const char *suffix,
                                GError **error);
gboolean file_target_read_sibling(FileTarget *parent, const char *suffix,
                                  gsize maximum, char **data, gsize *length,
                                  GError **error);
gboolean file_target_sibling_mtime(FileTarget *parent, const char *suffix,
                                   gint64 *out_sec, gint64 *out_nsec);
gboolean file_target_unlink_sibling(FileTarget *parent, const char *suffix,
                                    GError **error);
int file_target_fd(FileTarget *target);
gboolean file_target_write(FileTarget *target, const void *data, gsize length,
                           GError **error);
gboolean file_target_read(FileTarget *target, gsize maximum, char **data,
                          gsize *length, GError **error);
gboolean file_target_commit(FileTarget *target, GError **error);
/* Publish under the target name or a numbered variant without replacement. */
gboolean file_target_commit_unique(FileTarget *target, GError **error);
void file_target_free(FileTarget *target);
gboolean file_write_contents(const char *path, const char *protected_path,
                             const char *data, gsize length, GError **error);
gboolean file_make_parents(const char *path, GError **error);
#ifdef SIDESKETCH_TEST_IO
typedef enum {
  IO_WRITE,
  IO_FILE_SYNC,
  IO_RENAME,
  IO_DIRECTORY_SYNC
} FileIOStage;
void file_io_test_fail(FileIOStage stage, guint calls_before_failure);
void file_io_test_reset(void);
#endif
