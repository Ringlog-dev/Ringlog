/* ringlog/io.h: the only way storage code reaches the disk.
 *
 * Declarations and contract comments only. Where a comment here and section 4
 * of docs/spec.md differ, the spec wins.
 *
 * Rules for every call:
 *  - Returns a result or -errno. Callers never read the global errno.
 *  - A write returns the full length or an error. The backend finishes short
 *    writes and retries EINTR and EAGAIN on writes itself.
 *  - pread returns fewer than len bytes only at end of file.
 *  - A sync is never retried after it ran and failed. plog treats every sync
 *    failure as fatal.
 *  - Any call may suspend the calling coroutine, so callers must not assume
 *    that nothing else ran in between.
 *  - Code behind this interface runs on 64 KiB coroutine stacks: no large
 *    local buffers and no deep recursion.
 */
#ifndef RINGLOG_IO_H
#define RINGLOG_IO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/uio.h>

/* Called once per directory entry, with "." and ".." skipped.
 * Returns 0 to continue or a negative -errno to stop; list_dir then returns
 * that value. The name is valid only during the call, so a callback copies
 * it. A callback makes no io.h calls and never suspends: collect names, then
 * act after list_dir returns. */
typedef int (*rl_dirent_cb)(void *arg, const char *name);

struct rl_io_ops {
  /* Returns an fd >= 0 or -errno. */
  int     (*open)(void *ctx, const char *path, int flags, mode_t mode);
  /* Returns 0 or -errno. The fd is released even on error. Never retried. */
  int     (*close)(void *ctx, int fd);
  /* File size in bytes or -errno. */
  int64_t (*size)(void *ctx, int fd);
  /* Bytes read (less than len only at end of file, 0 at end of file) or -errno. */
  ssize_t (*pread)(void *ctx, int fd, void *buf, size_t len, uint64_t off);
  /* The full length or -errno. */
  ssize_t (*pwritev)(void *ctx, int fd, const struct iovec *iov, int n, uint64_t off);
  /* Returns 0 or -errno. A failure is fatal and the sync is never retried. */
  int     (*datasync)(void *ctx, int fd);
  /* Write everything, then datasync. Returns the full length or -errno.
   * sync_failed must not be NULL. It is set on every return path: false on
   * entry, and true only if the datasync ran and failed (the return value is
   * then that sync's -errno, whatever the errno is).
   * A write error, including ENOSPC and EDQUOT, leaves it false. On io_uring a
   * short or failed write cancels the linked sync with -ECANCELED. That is a
   * write outcome and never a sync failure: the backend finishes the write and
   * then syncs, or returns the write's error with *sync_failed false. */
  ssize_t (*pwritev_sync)(void *ctx, int fd, const struct iovec *iov, int n,
                          uint64_t off, bool *sync_failed);
  /* Each returns 0 or -errno. */
  int     (*truncate)(void *ctx, int fd, uint64_t len);
  int     (*rename)(void *ctx, const char *from, const char *to);
  int     (*unlink)(void *ctx, const char *path);
  int     (*mkdir)(void *ctx, const char *path, mode_t mode);
  /* Returns 0 or -errno. A failure is fatal and the sync is never retried. */
  int     (*sync_dir)(void *ctx, const char *path);
  /* Calls cb for each entry in unspecified order. Returns 0 after the last
   * entry, the callback's negative value if it stopped the listing, or -errno. */
  int     (*list_dir)(void *ctx, const char *path, rl_dirent_cb cb, void *arg);
  /* posix_fadvise. Advisory: returns 0 or -errno. */
  int     (*drop_cache)(void *ctx, int fd);
};

struct rl_io { const struct rl_io_ops *ops; void *ctx; };

#endif /* RINGLOG_IO_H */
