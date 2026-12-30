/* ringlog/plog.h: one partition's durable log.
 *
 * Declarations and contract comments only. Where a comment here and section 4
 * of docs/spec.md differ, the spec wins.
 *
 * plog knows nothing about sockets, shards or coroutines, and reaches the disk
 * only through io.h. This header must never include rt.h. plog is not
 * thread-safe: one flusher per partition makes every disk change.
 *
 * Error classes:
 *   -ENOSPC, -EDQUOT  recoverable write error
 *   -EIO              fatal write or sync error, and only those: the broker exits
 *   -EBADMSG          CRC failure or disk read error (clients see CORRUPT_LOG)
 *   -ERANGE           offset out of range
 *   -EINVAL, -ENOMEM  bad config, out of memory
 *
 * Code in this module runs on 64 KiB coroutine stacks: no large local buffers
 * and no deep recursion.
 */
#ifndef RINGLOG_PLOG_H
#define RINGLOG_PLOG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "ringlog/io.h"

#define RL_MAX_BATCH_BYTES (1048576 + 48) /* 1 MiB body plus the 48-byte header */

struct plog;

enum rl_policy { RL_SYNC, RL_INTERVAL, RL_NONE };

struct plog_cfg {
  enum rl_policy policy;
  uint32_t interval_ms;       /* default 50 */
  uint64_t segment_bytes;     /* default 64 MiB */
  uint32_t index_every_bytes; /* default 4096 */
  uint32_t pending_bytes;     /* default 2 MiB; at least RL_MAX_BATCH_BYTES */
  uint64_t retention_bytes;   /* 0 = off */
};

struct plog_recovery {
  uint64_t log_start, next_offset;
  uint32_t segments_scanned;
  uint64_t discarded_bytes; /* truncated crash tail */
  bool     index_rebuilt;
};

/* Creates the topic and partition directories and syncs the parent of every
 * new directory, then syncs data_dir and each topic directory, as spec
 * section 5 requires. Main runs it on the blocking backend before rt_run, so
 * the recording backend can test it (planted bug 7). data_dir must exist.
 * Returns 0 or -errno. A failed sync_dir is fatal (-EIO). */
int plog_init_dirs(const struct rl_io *io, const char *data_dir,
                   const char *topic, uint32_t partitions);

/* Recovers the partition in dir and opens it.
 *  - The caller owns *out and releases it with plog_close. On failure *out is
 *    NULL and everything is freed.
 *  - report may be NULL. It is filled only on success.
 *  - cfg and dir are copied. The rl_io struct, its ops table and its ctx must
 *    all outlive the plog.
 *  - A pread error during recovery returns -EBADMSG, not -EIO. The broker
 *    refuses that partition on -EBADMSG and refuses to start on any other
 *    error.
 *  - -ENOSPC while writing meta at the end of recovery does not fail open: the
 *    old meta stays.
 *  - -EINVAL: bad config (for example pending_bytes below RL_MAX_BATCH_BYTES).
 *    -ENOMEM: out of memory. -EIO: a failed sync. */
int plog_open(struct plog **out, const struct rl_io *io, const char *dir,
              const struct plog_cfg *cfg, struct plog_recovery *report);

/* Memory only, never suspends: assigns offsets and copies into the pending
 * buffer. Returns 0, -EAGAIN when that buffer is full, or -EINVAL when count is
 * 0 or len is above the 1 MiB body limit. */
int plog_append(struct plog *l, const void *records, uint32_t len,
                uint32_t count, uint64_t *base_offset);

/* May suspend. Only the partition's flusher calls these.
 *
 * plog_flush(l, true) syncs earlier-written bytes even when nothing is pending.
 * If it returns -ENOSPC or -EDQUOT, every pending batch is dropped, including
 * appends that arrived while it was suspended, and the broker fails every
 * waiter with STORAGE_FULL before it suspends again. The write is truncated
 * back to the last good length and the next offset is reset. If only the meta
 * write failed with -ENOSPC or -EDQUOT after the data landed, it returns 0.
 * A brand new partition whose first meta could not be written still accepts
 * appends into memory: plog_flush writes that meta before any batch, and if it
 * cannot, returns -ENOSPC or -EDQUOT as above. Any error with a failed sync is
 * -EIO. */
int plog_flush(struct plog *l, bool sync);
int plog_sync(struct plog *l);

/* Called only by the flusher. Replaces the offsets file and syncs it before
 * returning. May suspend. */
int plog_offset_commit(struct plog *l, const char *consumer, uint64_t offset);

/* May suspend. Returns whole, CRC-checked batches up to the visible end, at
 * most max_bytes of them but always at least one, even if that batch is larger
 * than max_bytes. cap must be at least RL_MAX_BATCH_BYTES, and max_bytes must
 * be at most cap. Returns the byte count (0 when offset equals the visible
 * end) or:
 *   -EBADMSG  CRC failure or a disk read error
 *   -ERANGE   offset out of range
 * Never -EIO, which is fatal. */
ssize_t plog_read(struct plog *l, uint64_t offset, void *buf, size_t cap,
                  size_t max_bytes);

uint64_t plog_visible_end(const struct plog *l);
uint64_t plog_log_start(const struct plog *l);
int64_t  plog_offset_get(const struct plog *l, const char *consumer); /* -1 = none */

/* Clean shutdown. Appends must have stopped, no other plog call may be in
 * flight (including a suspended plog_read), and the flusher has already run
 * plog_flush(l, true). Writes meta for the already-synced position unless the
 * plog had a fatal error. -ENOSPC while writing meta keeps the old meta and is
 * not an error. A sync failure is -EIO. May suspend. Never retries close() on
 * EINTR. Always frees the plog: the caller must not touch it afterwards, even
 * when this returns an error. */
int plog_close(struct plog *l);

#endif /* RINGLOG_PLOG_H */
