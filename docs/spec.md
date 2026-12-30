# Ringlog specification

Version 2.2 · December 2026

## 1. Purpose, goals and non-goals

Ringlog is a single-node, durable, partitioned commit-log broker written in C that never loses an acknowledged write, and the team proves that with fault injection and measured latency instead of claiming it. This document is the single specification: it replaces the original plan and the review notes.

Systems like Kafka rest on four operating-system problems: how the kernel buffers and flushes writes, how one process serves thousands of connections without a thread per connection, how memory is managed without a garbage collector, and what a crash leaves on disk. Ringlog makes the team solve each one.

**The system.** Producers append batches of records to partitions of named topics over TCP, and consumers fetch from any offset. The broker:

- acknowledges an append only after the topic’s durability policy is met
- serves reads by offset, sequentially, close to disk and network speed
- recovers to a consistent state after `kill -9` or simulated power loss, with no acknowledged record missing under `sync` and no corrupt record served
- runs shared-nothing: one pinned thread per core, each with its own `io_uring` instance and no locks on the data path

**Must ship by the end of week 4**

- thread-per-core runtime on `io_uring` with a user-level coroutine scheduler
- segmented, checksummed append-only log with a sparse offset index and crash recovery
- TCP Produce, Fetch, ListOffsets and Metadata with a binary protocol, batching and backpressure
- fault-injection harness that checks the durability contract in section 2
- benchmarks with p50, p99 and p99.9 latency and throughput, and a README that explains every design choice

**Cuttable in week 4, in this order:** size-based retention, then the offsets file with `CommitOffset` storage.

**Non-goals for this version:** compaction, replication (Raft and a TLA+ spec come after week 4), consumer groups, transactions, TLS or SASL, authentication, idempotent producers, Kafka wire compatibility, multi-node deployment, and macOS or Windows support. Retention is not in the must-ship list.

**Operating-system topics the project forces**

| OS area | Where it appears in Ringlog |
| --- | --- |
| File systems and durability | `fsync` and `fdatasync` semantics, torn writes, atomic `rename`, directory sync, segment recovery |
| Virtual memory and page cache | buffered versus `O_DIRECT` writes, index reads by `pread` (`mmap` stays a benchmark question), readahead |
| Scheduling | user-level coroutine scheduler, CPU pinning, timers, fairness between connections |
| Concurrency | lock-free SPSC rings between cores, memory ordering, atomics |
| Networking | non-blocking sockets, backpressure, framing, batching |
| Memory management | slab and arena allocators, buffer pool, leak and overflow detection |

**Platform.** Linux only, C11, GCC and Clang, CMake, `-Wall -Wextra -Werror`. Both developers use an ARM64 Ubuntu VM in UTM on a MacBook, but not the same release: Saatwik runs Ubuntu 24.04 (kernel 6.8, GCC 13, Clang 18, CMake 3.28, liburing 2.5) and Sumukh runs Ubuntu 26.04 (kernel 7.0, GCC 15, Clang 21, CMake 4.2, liburing 2.14). Ubuntu 24.04 is the reference platform, and CI runs on it. Docker’s default seccomp profile may block `io_uring`, so confirm on your install. On day 0, on both machines and on a GitHub runner, run `uname -r` and a 20-line `liburing` program that does one read. Keep data directories on the VM’s own ext4 disk, never on a folder shared with macOS. Apple Silicon VMs are aarch64 and GitHub runners are x86-64, so both architectures get exercised. VM timings are development numbers only, and `fsync` timings from a VM are never published.

**Platform rules.** Use only `liburing` functions available in 2.5 and `io_uring` features available in kernel 6.8. Do not require a CMake version newer than 3.28. Code builds without warnings under both compiler sets. The repository and data directories stay inside the VM, never in a folder shared with macOS. No benchmark numbers are published from either MacBook.

## 2. Durability contract and policies

What the broker promises depends on the topic’s durability policy, and under `sync` a consumer never reads a record that a power cut could still erase. An acknowledged record is one the broker has replied to with success. The test harness checks this contract.

| Policy | Broker acknowledges when | Fetch can read up to | After `kill -9` | After power loss |
| --- | --- | --- | --- | --- |
| `sync` | the batch is written and `fdatasync`ed | the synced end | every acknowledged record is present | every acknowledged record is present at the offset its acknowledgement gave |
| `interval` | the batch is written to the page cache; a sync runs every `interval_ms` (default 50) | the written end | every acknowledged record is present | everything acknowledged before the last completed sync started is present; the loss bound is one interval plus one sync |
| `none` | the batch is written to the page cache | the written end | every acknowledged record is present | unflushed data is lost |

Across all policies, a recovered log is a prefix of what was written, every record in it passes its CRC, and a batch is atomic. Under `sync`, that prefix contains every acknowledged record.

**The visible end** is the offset up to which Fetch may return data. It is the synced end under `sync` and the written end under `interval` and `none`. While the broker runs it never moves backwards, and no fetch goes past it. After a restart under `interval` or `none` it can be lower than before, because unsynced data may be lost in a power cut.

**Group commit.** One flusher per partition writes everything pending as one write, plus a sync under `sync`, whenever it is idle and anything is pending. There is no batching timer: batches form while a flush is in flight. Under `interval`, the same flusher also runs a sync when the timer is due.

**Acknowledgement rule.** Under every policy the broker completes a produce only when the end of its batch is at or below `plog_visible_end()`. The acknowledgement decision therefore lives inside plog, where the simulator can test it.

**Policy scope.** The policy is set per topic in the topic config (section 10), and Metadata returns it.

**Claim wording.** Wherever the README or any write-up states the guarantee, use this sentence: “no lost acknowledged write in any crash state of these workloads, under our disk model”. The disk model is defined in section 9.

## 3. System structure

```text
 Producers and consumers
        | TCP, every shard accepts
        v
+-------------------------------------------------------------+
| Every shard: one pinned thread, own io_uring, owns its      |
| partitions                                                  |
|                                                             |
|  Runtime and memory (rt.h)         Saatwik: slab, arena     |
|    coroutines and timers           Sumukh: everything else, |
|    io_uring loop                   incl. buffer pool        |
|    SPSC rings, wake-ups                                     |
|                                                             |
|  Connections and broker (Sumukh)                            |
|    frame parser, limits, routing to the owner shard         |
|    partition service, one flusher per partition            |
|        | plog_append, plog_flush, plog_read                 |
|        v                                                    |
|  Storage engine, plog (Saatwik)                             |
|    batches, segments, index, meta, recovery                 |
|    knows nothing about sockets, shards or coroutines        |
|        |                                                    |
|        v                                                    |
|  I/O interface, io.h: 14 calls, one backend chosen at start |
+---------+-------------------+-------------------+-----------+
          |                   |                   |
   Blocking backend    io_uring backend    Recording and faults
   (Saatwik; first     (Sumukh; production (Saatwik; logs calls,
   broker, comparison  from week 3)        injects faults)
   build)                    |                   |
          +---------+--------+                   v
                    v                     Simulated crash states
                  Disk
```

A request enters any shard, reaches the shard that owns its partition and touches the disk only through `io.h`. The broker layer is the only code that knows about both coroutines and storage, which is what lets the crash tests run the real storage code without a network or a scheduler.

## 4. Interfaces

Three headers let the two of you work in parallel: `io.h` and `plog.h` belong to Saatwik, and `rt.h` belongs to Sumukh. They freeze on days 1 and 2. After day 2, changing one needs both of you to approve the pull request.

**I/O interface (`io.h`).** It has 14 calls and three backends: blocking, `io_uring`, and recording with fault injection.

```c
typedef int (*rl_dirent_cb)(void *arg, const char *name);

struct rl_io_ops {
  int     (*open)(void *ctx, const char *path, int flags, mode_t mode);
  int     (*close)(void *ctx, int fd);
  int64_t (*size)(void *ctx, int fd);
  ssize_t (*pread)(void *ctx, int fd, void *buf, size_t len, uint64_t off);
  ssize_t (*pwritev)(void *ctx, int fd, const struct iovec *iov, int n, uint64_t off);
  int     (*datasync)(void *ctx, int fd);
  // Write everything, then datasync. *sync_failed separates a fatal sync error
  // from a recoverable write error such as ENOSPC.
  ssize_t (*pwritev_sync)(void *ctx, int fd, const struct iovec *iov, int n,
                          uint64_t off, bool *sync_failed);
  int     (*truncate)(void *ctx, int fd, uint64_t len);
  int     (*rename)(void *ctx, const char *from, const char *to);
  int     (*unlink)(void *ctx, const char *path);
  int     (*mkdir)(void *ctx, const char *path, mode_t mode);
  int     (*sync_dir)(void *ctx, const char *path);
  // Entries come in unspecified order, with "." and ".." skipped.
  int     (*list_dir)(void *ctx, const char *path, rl_dirent_cb cb, void *arg);
  int     (*drop_cache)(void *ctx, int fd);
};
struct rl_io { const struct rl_io_ops *ops; void *ctx; };
```

- Every call returns a result or `-errno`. No caller reads the global `errno`.
- A write returns the full length or an error. The backend finishes short writes and retries `EINTR` and `EAGAIN` itself.
- `pread` returns fewer than `len` bytes only at end of file, and 0 at end of file. Every backend, including the `io_uring` one, must finish short reads itself.
- Any call may suspend the calling coroutine, so storage code must not assume that nothing else ran in between.
- `drop_cache` uses `posix_fadvise`, which is advisory.
- `list_dir`: the callback returns 0 to continue or `-errno` to stop, and `list_dir` returns that value. The callback makes no `io.h` calls, so recovery collects the `.tmp` names first and unlinks them after the listing. The name pointer is valid only during the callback.
- `pwritev_sync`: `sync_failed` must not be NULL. It is set on every return path: false on entry, and true only if `datasync` itself fails after all bytes were written. A write error, including `ENOSPC`, leaves it false. plog maps any error with `sync_failed` true to `-EIO`, even `-ENOSPC`. `EINTR` and `EAGAIN` are retried for writes only, and a sync that ran and failed is never retried. On `io_uring`, a short or failed write cancels the linked sync with `-ECANCELED`. That is a write outcome, not a sync failure: the backend finishes the write and then syncs, or returns the write's error with `sync_failed` false.
- `close` always releases the fd, even on error, and is never retried on `EINTR`.
- Code behind `io.h` runs on 64 KiB coroutine stacks, so it uses no large local buffers and no deep recursion.

**Storage interface (`plog.h`).** A plog is one partition’s log. It knows nothing about sockets, shards or coroutines, so tests can drive it from a plain `main`.

```c
#define RL_MAX_BATCH_BYTES (1048576 + 48)   // one maximum batch: 1 MiB body plus the 48-byte header

struct plog;

enum rl_policy { RL_SYNC, RL_INTERVAL, RL_NONE };

struct plog_cfg {
  enum rl_policy policy;
  uint32_t interval_ms;        // default 50
  uint64_t segment_bytes;      // default 64 MiB
  uint32_t index_every_bytes;  // default 4096
  uint32_t pending_bytes;      // default 2 MiB, allocated outside the shared pools
  uint64_t retention_bytes;    // 0 = off
};

struct plog_recovery {
  uint64_t log_start, next_offset;
  uint32_t segments_scanned;
  uint64_t discarded_bytes;    // truncated crash tail
  bool     index_rebuilt;
};

// Creates topic and partition directories and syncs their parents (section 5).
// Main runs it on the blocking backend before rt_run. data_dir must exist.
int plog_init_dirs(const struct rl_io *io, const char *data_dir,
                   const char *topic, uint32_t partitions);
// -EBADMSG: the partition is refused (reported to clients as CORRUPT_LOG).
int plog_open(struct plog **out, const struct rl_io *io, const char *dir,
              const struct plog_cfg *cfg, struct plog_recovery *report);
// Memory only, never suspends: assigns offsets and copies into the pending buffer.
// Returns -EAGAIN when that buffer is full.
int plog_append(struct plog *l, const void *records, uint32_t len,
                uint32_t count, uint64_t *base_offset);
// May suspend. Only the partition's flusher calls these.
int plog_flush(struct plog *l, bool sync);
int plog_sync(struct plog *l);
// Called only by the flusher. Replaces the offsets file and syncs it before
// returning. May suspend.
int plog_offset_commit(struct plog *l, const char *consumer, uint64_t offset);
// May suspend. Returns whole, CRC-checked batches up to the visible end.
// Returns whole batches up to max_bytes, but always at least one.
// cap must be at least RL_MAX_BATCH_BYTES, and max_bytes must be at most cap.
// -EBADMSG: CRC failure or a disk read error (sent to clients as CORRUPT_LOG).
// -ERANGE: the offset is out of range. Never -EIO, which is fatal.
ssize_t plog_read(struct plog *l, uint64_t offset, void *buf, size_t cap,
                  size_t max_bytes);
uint64_t plog_visible_end(const struct plog *l);
uint64_t plog_log_start(const struct plog *l);
int64_t  plog_offset_get(const struct plog *l, const char *consumer);  // -1 = none
int plog_close(struct plog *l);
```

**Contracts.**

- `plog_open`: the caller owns `*out`, released by `plog_close`. On failure `*out` is NULL and everything is freed. `report` may be NULL and is filled only on success. `cfg` and `dir` are copied. The `rl_io` struct, its ops table and `ctx` must all outlive the plog. A `pread` error during recovery returns `-EBADMSG`, not `-EIO`. `-ENOSPC` while writing `meta` at the end of recovery does not fail open. The broker refuses a partition on `-EBADMSG` and refuses to start on any other error. `-EINVAL` means a bad config, for example `pending_bytes` below `RL_MAX_BATCH_BYTES`. `-ENOMEM` and `-EIO` (a failed sync) are also possible.
- `plog_append` returns 0, `-EAGAIN` when the pending buffer is full, or `-EINVAL` when `count` is 0 or `len` is above the 1 MiB body limit.
- `plog_flush(l, true)` syncs earlier-written bytes even when nothing is pending. If it returns `-ENOSPC` or `-EDQUOT`, all pending batches are dropped, including appends that arrived while it was suspended, and the broker fails every waiter with `STORAGE_FULL` before it suspends again. If only the `meta` write failed with `-ENOSPC` or `-EDQUOT` after the data landed, it returns 0. A brand new partition whose first `meta` could not be written still accepts appends into memory: `plog_flush` writes that `meta` before any batch, and if it cannot, returns `-ENOSPC` or `-EDQUOT` as above.
- `plog_read`: `max_bytes` bounds the response, but at least one batch is always returned, even above `max_bytes`. It matches the `max_bytes` that Fetch already carries on the wire.
- `plog_close`: appends must have stopped, no other plog call may be in flight (including a suspended `plog_read`), and the flusher must have run `plog_flush(l, true)`. It writes `meta` for the already-synced position unless the plog had a fatal error. `-ENOSPC` there keeps the old `meta` and is not an error. A sync failure is `-EIO`. It may suspend, never retries `close()` on `EINTR`, and always frees the plog, so the caller must not touch it afterwards.
- Storage code runs on 64 KiB coroutine stacks, so it uses no large local buffers and no deep recursion.

One flusher per partition makes every disk change: writes, syncs, segment rolls, `meta` updates, offsets-file replacements and retention deletes. Appends may land in the pending buffer while a flush is suspended, and reads may run beside it. Nothing else needs coordinating.

**Error codes from plog.** `-ENOSPC` or `-EDQUOT` mean a recoverable write error. `-EIO` means a fatal write or sync error, and only those: the broker exits on it. A bad read is never `-EIO`: `plog_read` returns `-EBADMSG` for a CRC failure or a disk read error, which clients see as `CORRUPT_LOG`, and `-ERANGE` for an offset out of range. `plog_open` returns `-EBADMSG` for a refused partition.

**Comparison build.** plog is not thread-safe. The thread-per-connection build gives each partition one mutex and one flusher thread, and wraps `io.h` so the mutex is released during each blocking call and taken again afterwards. That mirrors a coroutine suspending. Holding the mutex across a flush would block appends and destroy group commit, which would make the comparison unfair.

**Runtime interface (`rt.h`).**

```c
struct rt_waiter;
struct rt_event { struct rt_waiter *head, *tail; };

#define RL_SHUTDOWN_GRACE_MS 2000  // rt_send_all keeps working this long after rt_stop
#define RL_SEND_MAX_IOV 16

struct rt_msg {
  void (*handler)(struct rt_msg *m);  // runs on the target shard; must not suspend; may rt_spawn
  struct rt_msg *next;                // overflow list link, owned by the runtime in flight
  // payload fields follow
};

int      rt_run(unsigned shards, void (*init_fn)(unsigned shard));  // start the pinned shard threads
void     rt_stop(void);                             // ask every shard to finish; thread-safe, idempotent
bool     rt_stopping(void);                         // true once rt_stop has been called
int      rt_join(void);                             // main thread: wait until every shard is idle
int      rt_wait_signal(int *signo);                // SIGTERM, SIGINT and SIGUSR1
unsigned rt_shard_id(void);
int      rt_spawn(void (*fn)(void *), void *arg);   // on the current shard
void     rt_yield(void);
void     rt_sleep_ms(uint32_t ms);
void     rt_event_wait(struct rt_event *e);         // suspend until signalled
int      rt_event_wait_timeout(struct rt_event *e, uint32_t ms);  // 0 if signalled, -ETIMEDOUT otherwise
void     rt_event_signal(struct rt_event *e);       // same shard only
int      rt_accept(int listen_fd);
// Both return -ETIMEDOUT. 30 s in the middle of a frame, 5 minutes between frames.
ssize_t  rt_recv(int fd, void *buf, size_t len, uint32_t timeout_ms);
ssize_t  rt_send_all(int fd, const struct iovec *iov, int n, uint32_t stall_ms);
int      rt_close(int fd);
void     rt_shard_send(unsigned shard, struct rt_msg *m);  // never blocks
```

**Runtime contracts.**

- `rt_run` returns once all shards are set up: 0, or `-EINVAL`, `-ENOMEM`, `-EAGAIN` or another `-errno`, after stopping and joining whatever started. It does not wait for `init_fn`. `init_fn` runs as each shard's first coroutine and may suspend, and none starts until every shard's setup has succeeded. "Recover all, then listen" is a barrier the broker builds on top. `rt_run` blocks `SIGTERM`, `SIGUSR1` and `SIGINT` in the calling thread before creating shards and leaves them blocked.
- `rt_join` is called from the main thread once per `rt_run`, after `rt_run` returned 0; otherwise `-EINVAL`. It blocks until `rt_stop` has been called, no coroutine is alive on any shard and every sent message has been handled. Then it joins the shard threads, frees the runtime and returns 0. `rt_run` may then be called again, and it resets `rt_stopping()` to false.
- `rt_wait_signal` is main thread only and is a plain `sigwait`. It returns 0 and sets `*signo`, or `-EINVAL` from a shard or before `rt_run`. It never returns `-ECANCELED`. `SIGINT` is treated like `SIGTERM`. A fatal storage error does not go through `rt_stop`: the shard logs with an unbuffered `write(2)` and calls `_exit(1)`.
- `rt_spawn` returns 0, `-ENOMEM` (no stack) or `-EAGAIN` (per-shard limit). The new coroutine runs only after the caller suspends or yields, in FIFO order. On success the coroutine owns `arg`; on failure the caller keeps it. It may be called from a message handler and is still allowed after `rt_stop`.
- Cancellation. After `rt_stop`, `rt_accept` and `rt_recv` return `-ECANCELED` at once, unless the receive had already completed, in which case its result is returned. Once `rt_recv` returns, for any reason, the kernel no longer uses `buf`. `rt_send_all` keeps working for `RL_SHUTDOWN_GRACE_MS` and then returns `-ECANCELED`. `rt_stop` wakes every event waiter once, and later waits work normally. `rt_event_wait_timeout` returns 0 if signalled or woken by `rt_stop`. `rt_stop` does not cut a sleep short, so keep sleeps brief. File I/O is never cancelled.
- `rt_accept` returns a non-blocking, close-on-exec fd. On `-EMFILE` the accept loop sleeps before retrying.
- `rt_recv` is a single receive: 1 to `len` bytes, 0 for EOF, or `-errno`. `len` of 0 and `timeout_ms` of 0 are `-EINVAL`. `-ETIMEDOUT` comes only if no bytes arrived, data racing with a timeout wins, and data and an error never come together. The timeout is per call, so a slow-drip client can hold a frame open. That limitation is accepted.
- `rt_send_all` sends the full count (the sum of the iov lengths) or returns a negative error, never a partial count, and does not use `MSG_WAITALL`. `n` is 1 to `RL_SEND_MAX_IOV`, otherwise `-EINVAL`, because the runtime copies the iov onto a 64 KiB stack. `stall_ms` is time without progress, and 0 is `-EINVAL`. After any error except `-EINVAL`, part of the data may have been sent: the amount is not reported and the caller closes the connection. There is no `SIGPIPE`: the result is `-EPIPE` or `-ECONNRESET`. One sender per fd at a time, and buffers stay valid until return.
- `rt_close` always releases the fd, even on error, and requires that no other coroutine is suspended on it. A reader and a writer that share an fd use `shutdown(fd, SHUT_RDWR)` to wake the other, and the last one out closes.
- `rt_shard_send` never blocks and never allocates, because its overflow list is threaded through `rt_msg.next`. Main is not a shard and cannot call it. The target must be another shard, because for its own shard the caller does the work directly. It is still allowed after `rt_stop`. For `SIGUSR1`, main bumps an atomic counter that a coroutine on each shard polls.

**Event semantics.** A signal wakes every coroutine that is waiting at that moment and is not remembered, so a signal with no waiters is lost. Callers recheck their condition in a loop. The timeout form serves the interval timer. Receive and send have their own timeouts, because an event timeout cannot interrupt a suspended send or receive.

**Context switches.** Every coroutine switch goes through one function from week 1, and the ASan and TSan fiber annotations live there. Otherwise both sanitizers report false errors once coroutines switch stacks. The hand-written assembly switch replaces the `ucontext` body of that function and nothing else.

## 5. On-disk formats

All integers are little-endian and are encoded and decoded field by field, never by casting a struct onto a buffer. Every CRC is CRC32C and covers everything after the CRC field itself, except in the `.idx` footer, where it covers everything before it. A `string` is a `u16` length followed by that many bytes.

**Batch header (48 bytes).** One produce request becomes one batch: this header, then its records. Fetch returns batches exactly as stored, so a client can check the same CRC.

| Byte | Field | Type | Notes |
| --- | --- | --- | --- |
| 0 | `crc32c` | u32 | Covers everything after this field |
| 4 | `length` | u32 | Bytes after the header; check against the 1 MiB limit before use |
| 8 | `magic` | u8 | Format version, starts at 1, so zero-filled bytes never look valid |
| 9 | `attributes` | u8 | 0 for now |
| 10 | `reserved` | u16 | 0 |
| 12 | `record_count` | u32 | At least 1 |
| 16 | `base_offset` | u64 | Set by the broker, which then computes the CRC |
| 24 | `timestamp_ms` | i64 | Broker time |
| 32 | `producer_id` | u64 | 0, reserved for idempotent producers |
| 40 | `sequence` | u32 | 0, reserved |
| 44 | `last_offset_delta` | u32 | The next batch starts at `base_offset + last_offset_delta + 1` |

**Record.** `offset_delta` u32, `key_len` i32 (−1 = no key), `value_len` i32 (−1 = delete), then the key bytes and the value bytes.

**Other layouts**

| File | Layout |
| --- | --- |
| `meta` | `crc32c` u32, `version` u16, `reserved` u16, `segment_base` u64, `position` u64. The position is the last known synced position inside the segment that starts at `segment_base` |
| `offsets` | `crc32c` u32, `version` u16, `reserved` u16, `count` u32, then per entry a consumer name `string` and an `offset` u64 |
| `.idx` | entries of (`relative_offset` u32, `position` u32), then a footer: `entry_count` u32, `log_size` u64, `next_offset` u64, `crc32c` u32 |

**Directory layout**

```text
data/LOCK                      held with flock for the process lifetime
data/<topic>/<partition>/
  00000000000000000000.log     sealed segment, never modified
  00000000000000000000.idx     its index
  00000000000000081920.log     active segment; its index lives only in memory
  meta                         format version, segment base, synced position, CRC
  offsets                      committed offset per consumer name, CRC
```

- Segment files are named by their base offset as 20 digits. A segment rolls when it passes 64 MiB.
- The index has one entry per 4 KiB of log and always points at a batch boundary. A sealed segment’s `.idx` is written at the roll.
- The shard number never appears on disk, so the shard count can change between restarts.
- `meta` and `offsets` are replaced by writing a `.tmp` file, syncing it, renaming it and syncing the directory.
- Topic and consumer names match `[A-Za-z0-9_-]{1,64}`, which also blocks path tricks such as `..`.

**Creating a partition.** `data/` must already exist, or the broker refuses to start. The order is fixed: create the directories, create the first `.log`, `sync_dir`, write `meta`, then write batches. If the first `meta` cannot be written, appends still wait in memory and `plog_flush` writes that `meta` before any batch. Before the first append, sync the parent of every new directory: `data/` for a new topic directory, and the topic directory for a new partition directory. Otherwise a power cut can lose the whole partition. A partition directory with no `.log` and no `meta` is fresh, and so is a missing `meta` beside an empty log. A missing `meta` beside data, or a `meta` with a bad CRC, means the partition is refused with `CORRUPT_LOG`.

**Parent syncs at every startup.** A kill between `mkdir` and the parent sync leaves a directory that no longer looks new at restart, so its parent would never be synced and a later power cut could lose the whole partition. So at every startup, before accepting appends, the broker syncs `data/` and each topic directory.

**When `meta` is replaced.** After the log bytes it describes are synced, at every segment roll, after every 16 MiB synced, on clean shutdown, and at the end of recovery for the newest segment.

## 6. Wire protocol and error codes

A request is `length` u32, `api` u16, `version` u16, `correlation_id` u32, then the payload. A response is `length` u32, `correlation_id` u32, `error` u16, `reserved` u16, then the payload. `length` counts the bytes after itself. Responses may arrive out of order, so clients match on the correlation id. All integers are little-endian, and a `string` is a `u16` length plus bytes.

**Payloads**

| API | Request payload | Response payload |
| --- | --- | --- |
| 1 Produce | `topic` string, `partition` u32, `record_count` u32, then the records (the rest of the frame) | `base_offset` u64 |
| 2 Fetch | `topic` string, `partition` u32, `offset` u64, `max_bytes` u32, `max_wait_ms` u32 | `log_start` u64, `visible_end` u64, then whole batches (the rest of the frame) |
| 3 ListOffsets | `topic` string, `partition` u32, `consumer` string (empty means none) | `log_start` u64, `visible_end` u64, `committed` i64 (−1 = none) |
| 4 CommitOffset | `topic` string, `partition` u32, `consumer` string, `offset` u64 | empty |
| 5 Metadata | empty | `topic_count` u32, then per topic: `name` string, `partition_count` u32, `durability` u8 (0 `sync`, 1 `interval`, 2 `none`), `interval_ms` u32 |

**Rules**

- Fetch starts at the batch that contains the offset, so the client skips earlier records inside it. It always returns at least one batch when data exists, even above `max_bytes`, because otherwise a large batch would block a consumer forever.
- Fetch at the visible end returns no batches at once. Without long-poll, `max_wait_ms` stays in the format and is ignored, and the client sleeps before retrying.
- `ListOffsets` ships in week 2 and returns `committed` = −1 until the offsets file exists. `CommitOffset` returns `UNSUPPORTED_API` until week 4.
- Before appending, the broker checks that the record lengths add up exactly, that the offset deltas run 0 to n−1, and that the batch body is at most 1 MiB.
- The wire format and the file format for `ListOffsets` and `CommitOffset` are frozen now, even though `CommitOffset` is built last, so cutting it later forces no format change.
- A partition is owned by shard `(hash(topic) + partition) % shards`.

* The shard owner hash is 64-bit FNV-1a over the topic name bytes, so benchmark placement is repeatable.
* The server clamps `max_bytes` in Fetch to 1 MiB + 48 bytes, one maximum batch, and `plog_read` always has a buffer that large.
* A produce with zero records, or with a `key_len` or `value_len` below −1, returns `BAD_REQUEST`.
* Error responses carry no payload. The first protocol version is 1.

**Error codes**

| Code | Name | When |
| --- | --- | --- |
| 0 | `OK` | success |
| 1 | `BAD_REQUEST` | malformed frame or payload, or a length that does not add up |
| 2 | `UNSUPPORTED_VERSION` | unknown `version` for that API |
| 3 | `UNSUPPORTED_API` | unknown API id, or `CommitOffset` before it is built |
| 4 | `UNKNOWN_PARTITION` | topic or partition not in the config |
| 5 | `OFFSET_OUT_OF_RANGE` | fetch below the log start or above the visible end |
| 6 | `BATCH_TOO_LARGE` | batch body above 1 MiB |
| 7 | `STORAGE_FULL` | the disk is full; appends fail, reads continue |
| 8 | `CORRUPT_LOG` | the partition was refused at recovery, or a read failed its CRC |
| 9 | `SHUTTING_DOWN` | the broker is stopping |

## 7. Request paths, cross-shard messages and limits

A request enters through any shard, reaches the shard that owns its partition, and touches the disk through one interface. Every shard has its own `SO_REUSEPORT` listener, so a request often arrives on a shard that does not own the partition.

**Produce**

1. The connection’s reader coroutine receives a full frame, validates it and finds the owner shard.
2. It dispatches in arrival order, directly if this shard is the owner, otherwise through the ring. Order per connection and partition is therefore preserved.
3. The owner calls `plog_append`, which assigns offsets and copies the records. The request joins the partition’s waiting list.
4. The flusher takes everything pending and writes it: with `pwritev_sync` under `sync`, with `pwritev` under the other policies. New appends collect in the next buffer meanwhile.
5. On completion the flusher advances the visible end and completes each covered request.
6. The connection’s writer coroutine sends the response. Nothing before step 5 may send a success.

**Fetch**

1. The owner rejects offsets outside the range from the log start to the visible end. An offset equal to the visible end returns no batches.
2. A binary search finds the segment, and the index gives the nearest earlier position.
3. `plog_read` fills a pool buffer, checks each batch’s CRC and trims to whole batches.
4. The response is sent from that buffer, which returns to the pool once the send completes.

Checking the CRC on every read is what backs “no corrupt record served”. It rules out zero-copy `splice` for now, and the question is revisited only if a profile shows the copy matters.

**Cross-shard messages**

- **Ownership.** A message always returns to the shard that allocated it. Produce is a request and a reply. Fetch adds a third message that releases the owner’s buffer after the send.
- **Full ring.** The sender keeps a local FIFO list and retries on each loop. It never blocks, because two shards waiting on each other’s full rings would deadlock. While its local FIFO is non-empty, a shard sleeps at most 1 ms. Receiver-side wake-ups are added only if measurement shows a need.
- **Wake-up.** The consumer sets its `sleeping` flag, issues a sequentially consistent fence, then rechecks its rings. The producer pushes, issues the same fence, then writes the `eventfd` only if the flag is set. Without both fences a wake-up can be lost.
- **Forwarding cost.** With N shards and random placement, about (N − 1)/N of requests need forwarding, so 75% at 4 shards. Expect that in the scaling chart and explain it.

**Limits and backpressure**

| Limit | Starting value | When reached |
| --- | --- | --- |
| Batch body | 1 MiB | `BATCH_TOO_LARGE` |
| Request frame | 1 MiB + 4 KiB | Close the connection |
| In flight per connection (requests plus unsent responses) | 4 MiB or 64 requests | Stop receiving; TCP slows the client |
| Pending buffer per partition | 2 MiB, allocated outside the shared pools | Appends for that partition queue in arrival order |
| Receive pool per shard | 32 MiB | Requests wait in arrival order for a buffer |
| Fetch response pool per shard | 32 MiB | Fetches wait in arrival order for a buffer |
| A receive that stalls in the middle of a frame, or a send that stalls | 30 s | `-ETIMEDOUT`: close the connection, which frees its buffers |
| Coroutine stack | 64 KiB, or 256 KiB under sanitizers, plus a guard page | Crash at once with `SIGSEGV` |
| Work per coroutine before it yields | 64 requests | Yield to the others |
| Idle connection (receive between frames) | 5 minutes | Close the connection; if requests are still in flight, keep it open and wait again |
| Connections per shard | 4,096 | Refuse new connections |
| Open files | soft limit raised to the hard limit at startup | Fail with a clear message if the hard limit is too low |

Pending buffers sit outside both pools, so requests that hold every pool buffer can never stop a flusher from getting its buffer, and the flush that would free them always runs. Fetch responses use their own pool, so a slow reader cannot starve produce traffic.

## 8. Invariants, recovery and failure rules

Five invariants carry the durability contract, and each one is written as a comment beside the code that keeps it.

1. Under `sync`, a success is sent only after the sync covering that batch has completed.
2. A new segment is created only after the previous one is fully synced, under every policy.
3. No append goes into a segment until its directory entry is synced.
4. `meta` is written only after the log bytes it describes are synced.
5. The visible end never moves backwards, and no fetch goes past it.

**Rolling a segment.** The flusher rolls when the active segment passes 64 MiB: sync the log, write and sync its `.idx`, create the new `.log`, sync the directory, then replace `meta`.

**Recovery, per partition.** “Sealed” means “not the newest `.log`”, never “has an `.idx`”.

1. List the directory, delete `.tmp` files, and read `meta`. Apply the missing-`meta` rules in section 5. If `meta` names a missing segment, refuse the partition.
2. For each sealed segment, check the `.idx` footer and that its next offset equals the next file name. If the index is missing or bad, rescan the segment and rebuild the index. Damage inside a sealed segment is always corruption, even after the position in `meta`, because the next segment is created only after the previous one is fully synced and truncating would leave a gap. Refuse the partition and report `CORRUPT_LOG`.
3. For the newest segment, delete any `.idx` for it. Sync it, drop its cached pages, then scan from the start, checking length, magic, CRC and that `base_offset` is the one expected. An empty newest segment is valid, and its next offset is its file name. An `.idx` without a `.log` is deleted. If the new `.log` was lost in a crash, the previous segment is newest again and nothing is lost, because no append happens before `sync_dir`.
4. At the first bad batch in the newest segment, compare (segment base, position) with `meta` as a pair. If `meta` names an older segment than the newest, everything in the newest segment is after the synced position: truncate there and sync. If `meta` names the newest segment, damage before its position, or a file that ends before it, means refuse the partition and report `CORRUPT_LOG`; damage after it is a crash tail, so truncate there and sync.
5. Sync the directory, write `meta` for the newest segment, keep the index built during the scan, and open for traffic.

Step 2 also compares `log_size` in the `.idx` footer with the real size of the `.log` file. A mismatch means the index is rebuilt, not trusted.

Only one segment per partition is scanned, so restart time should depend on segment size and partition count, not on log size. The recovery benchmark tests that claim.

**Known limits of recovery.** Bit rot between the last `meta` update and the end of the log looks like a crash tail and is truncated, so log the number of discarded bytes. `drop_cache` is advisory.

**Failure rules**

| Failure | Response |
| --- | --- |
| Sync error on a file or directory, including `ENOSPC` | Log it with an unbuffered `write(2)` and `_exit(1)` at once, not through `rt_stop`. Never retry the sync |
| Write error `ENOSPC` or `EDQUOT` | Truncate to the last good length, fail every pending append with `STORAGE_FULL`, reset the next offset. Reads continue. If the truncate fails, exit |
| `EINTR` or `EAGAIN` on a write | The backend retries. A sync that ran and failed is never retried |
| Any other write error | Fatal: log it with `write(2)` and `_exit(1)` |
| Short write inside a linked write and sync | The kernel breaks the chain and cancels the sync with `-ECANCELED`, which is not a sync failure. The backend writes the rest, then syncs, or returns the write's error with `sync_failed` false |
| `plog_flush` returns `-ENOSPC` or `-EDQUOT` | Drop all pending batches, including appends that arrived while suspended. The broker fails every waiter with `STORAGE_FULL` before suspending again |
| CRC failure on a read | Return `CORRUPT_LOG`, never the bytes |
| Client disconnects mid-request | The append still completes. Free the connection only after its last in-flight request returns |
| Connection lost before a response | The client cannot know the outcome. A retry may duplicate, so delivery is at-least-once |
| `SIGTERM` or `SIGINT` | `rt_stop`, drain connections, then flush and sync all partitions, write `meta`, exit (section 10) |
| A second broker on the same data directory | The `flock` on `data/LOCK` fails; refuse to start |

After a failed `fsync`, a restart can read pages from the cache that never reached the disk. That is why the broker exits on any sync error, and why recovery syncs and drops the file’s cached pages before it scans.

**A full disk is not a failed sync.** The broker handles `-ENOSPC` and `-EDQUOT` outside a normal append like this, and stays alive.

- **Roll fails.** A roll can be abandoned only until the new `.log` is created. If creating it fails, no file exists, so keep the old segment, return `STORAGE_FULL` to the waiting producers and try again on a later flush. Once the new `.log` exists, the roll must finish. Never remove it and go back to the old segment: the unlink is not synced, so a power cut can bring the empty `.log` back, the old segment then counts as sealed with a next offset that no longer matches, and the partition is refused.
- **`meta` write fails, partition not new.** Keep the old `meta` and retry later. This is safe because an older `meta` is still true. If the failure comes at the end of a roll, keep using the new segment.
- **`meta` write fails, partition brand new.** There is no old `meta`, so no batch is written until the first `meta` is written. Appends still go into the pending buffer, so a flush runs and retries the `meta`. If it cannot write it, `plog_flush` returns `-ENOSPC` or `-EDQUOT`, and the broker fails the waiting producers with `STORAGE_FULL`. Otherwise the next restart would see data without `meta` and refuse the partition.
- **End of recovery.** The same rules apply, so a full disk never stops the broker from starting and serving reads.
- **A sync error stays fatal.** It exits the process, as the failure table says.

`STORAGE_FULL`, like a lost connection, does not prove the record is absent after a later power cut.

**Retention (stretch, off by default).** `retention_bytes` per partition. The flusher deletes one segment at a time, oldest first, with `sync_dir` after each, because otherwise a power cut can persist a later unlink but not an earlier one and leave a gap. It advances the log start in memory first. A segment with active reads stays open until those reads finish, and the segment that `meta` names is never deleted. After a power cut, or after `kill -9` between the in-memory advance and the unlink, the log start can move backwards. Fetch below the log start returns `OFFSET_OUT_OF_RANGE`, and `ListOffsets` still returns the committed offset as stored.

## 9. Verification

The verification layer is what makes Ringlog credible: every durability claim has a test that tries to break it. The `kill -9` test alone proves little, because the page cache survives a killed process, so it passes even if every `fsync` is deleted. The power-loss simulator is the test that checks the sync promise.

**Power-loss simulator**

1. **Record.** The recording backend logs the start and end of every state-changing call. The test also logs each acknowledgement, with its offset, in the same sequence.
2. **Cut.** Choose any point in that log as the crash.
3. **Build a disk.** Start from what completed syncs guarantee. A sync covers only writes that finished before it started. Then add a subset of the remaining changes, where a change is a 512-byte sector or a metadata operation (file size, directory entry, rename, unlink, truncate). A sector written several times since the last sync may survive as any one of its versions.
4. **Recover.** Run the real `plog_open` on the result and check the contract.
5. **Crash again.** Record that recovery, cut it at each point and recover once more.

The simulator tries every subset when 10 or fewer changes are unsynced. Above that it samples with a seed and prints the seed on failure. Keep segments and batches tiny so rolls happen often. Torn 512-byte sectors are kept, because a loss inside one group commit is the bug the synced position exists for.

**Disk model.** The simulator assumes a harsher disk than ext4 really is: any subset of unsynced changes can persist in any order. The result is stated as “no lost acknowledged write in any crash state of these workloads, under our disk model”.

**Sector rules.** The model treats a 512-byte sector as atomic: it holds either its old content or its new content, never a mix. A sector lost at the tail of a file goes back to its last synced content, with zeros only after that. The recording backend also has a test hook that runs in the middle of a call and can append or read, so interleavings between a flush and a produce or fetch are explored too.

**Parent-sync case.** The simulator has one more case: kill the process while keeping the unsynced changes pending, restart, append, then cut power. It fails if startup does not sync `data/` and each topic directory.

**What the checker asserts.** Let A be the acknowledged records, S the records sent and R the records recovered.

- Under `sync`, every record in A is in R at the exact offset the acknowledgement gave.
- Under `interval`, every record acknowledged before the last completed sync started is in R.
- Everything in R is in S, in append order with no gaps, and every CRC passes.
- Appending after recovery works, and those records survive the next crash too.
- Under `sync`, nothing a fetch returned before the crash is missing afterwards.

The two of you write the checker’s assertions yourselves. If an agent writes both the storage code and its checker, the same misunderstanding can pass in both.

**Test the tests.** Build deliberately broken variants and require the harness to catch each one in CI:

1. skip the data sync
2. skip the directory sync after creating a segment
3. acknowledge before the sync completes
4. ignore the CRC during recovery
5. write `meta` before the log is synced
6. let fetch read past the visible end
7. skip the parent directory sync when creating a partition

Planted bug 3 reads: plog advances the visible end before the sync completes.

“The harness catches 7 of 7 planted durability bugs” is stronger evidence than a count of crash states alone.

**Test layers**

| Layer | Target | Runs |
| --- | --- | --- |
| Unit, under ASan and UBSan | codec, CRC, index, allocators, ring, topic config parser | every pull request |
| Stress, under TSan | SPSC ring and shard wake-ups, with random delays | every pull request |
| Fuzz, libFuzzer with Clang | frame parser, batch decoder, topic config parser, `plog_open` on arbitrary bytes | 60 s per pull request, longer nightly |
| `kill -9` over TCP | whole broker, all three policies | fixed seeds per pull request, random seeds nightly |
| I/O conformance | the same test suite against the blocking and `io_uring` backends | every pull request |
| Build isolation | storage tests built without linking the runtime | every pull request |

The `kill -9` driver waits for the killed process to be reaped before it restarts the broker. Any failing seed is saved as a regression test.

**Evidence published.** The README reports how many crash states were checked, how many bugs the harness found and fixed, including the early ones, and the exact commands to reproduce the run. Every bug goes into `docs/bugs.md` with its seed, cause and fix, on the day it is found.

## 10. Configuration and observability

Topics come from one config file read at startup, so the list never changes while the broker runs and shards read it without locks.

**Topic config format.** One line per topic. `#` starts a comment. Unknown keys are an error.

```text
topic orders partitions=8 durability=sync
topic clicks partitions=4 durability=interval interval_ms=50
```

| Key | Meaning | Default |
| --- | --- | --- |
| `partitions` | number of partitions | required |
| `durability` | `sync`, `interval` or `none` | required |
| `interval_ms` | sync period under `interval` | 50 |
| `retention_bytes` | size limit per partition | off |

The broker refuses to start if a topic’s partition count is lower than what is on disk. For benchmarks, use a partition count that is a multiple of the shard count.

**Broker flags.** `--data-dir`, `--port`, `--shards`, `--topics` (the topic config path) and `--stats-path`. A topic that exists on disk but not in the config gets a warning in the log and stays closed.

**Stats.** On `SIGUSR1`, each shard appends one JSON object per line to a stats file. It holds: connections, requests received, requests forwarded, requests handled per shard, bytes appended, flush count, flush batch sizes, ring-full events, and an `fsync` latency histogram.

**Latency histogram.** Powers of two, each split into 16 buckets. One implementation is shared by the load generator and the broker’s stats.

**Logging.** One line per event on stderr, written by the owning shard without locks. A fatal error is logged with an unbuffered `write(2)` before `_exit(1)`.

**Startup order.** Raise the open-file limit, take the `flock` on `data/LOCK`, read the topic config, recover every partition, then open the listeners. A partition refused at recovery answers `CORRUPT_LOG` and does not stop the others.

**Shutdown.** `SIGTERM` and `SIGINT` are the same.

1. Main returns from `rt_wait_signal` and calls `rt_stop()`.
2. Accept loops and readers exit through `-ECANCELED`. In-flight requests finish, writers drain within `RL_SHUTDOWN_GRACE_MS`, and connections close.
3. Only when connections on all shards are gone does each flusher run `plog_flush(l, true)` and then `plog_close(l)`. Otherwise a forwarded append can reach a closed plog.
4. `rt_join()` returns, and main releases the `flock` and exits.

After `rt_stop`, a loop must not wait without a timeout unless something is guaranteed to signal it, and must never loop without suspending. While connections remain on any shard, a flusher keeps flushing and waits with `rt_event_wait_timeout`. It does the final flush and close only when `rt_stopping()` is true and connections on all shards are gone. Later waits suspend normally, so the risk of waiting is a hang, not a spin. Skipping the wait because `rt_stopping()` is true is what spins and starves the connections being drained.

Week 1 needs only the single-shard version. Cross-shard draining arrives with multi-shard work in week 3.

## 11. Benchmarks and decisions left to measurement

Benchmarks answer design questions and give numbers a reader can trust, so every result states its hardware, kernel, file system and command line. We set real targets after the week-2 baseline against `fio` on the same machine. Until then the goal is relative: sequential append throughput within the same order of magnitude as `fio` with the same block size and sync policy, and a flat p99 as connections increase.

| Benchmark | Question it answers | Compared against |
| --- | --- | --- |
| Raw disk append | What is the ceiling for sequential writes with each sync policy? | `fio` with matching block size and `fsync` setting |
| Produce throughput and latency | How close does the broker get to the disk ceiling, and what are p50, p99 and p99.9? | the `fio` ceiling, and the comparison build |
| Fetch throughput | Is sequential read limited by the page cache, `O_DIRECT` or the network? | the same broker with each read mode |
| Connection scaling | Does p99 stay flat as connections grow? | the comparison build |
| Core scaling | Does throughput grow with shards, and where does it stop? | 1, 2, 4 and all shards on the same machine |
| Recovery time | How long does restart take as the log grows? | log sizes of increasing scale |
| Optional: real broker | How does one partition compare with an existing broker on the same box? | Redpanda or Kafka, same record size and sync policy |

**The comparison build.** Blocking sockets, one thread per connection, the same storage engine and the same group commit, so the gap measures the runtime alone. It is minimal and is built first in week 4. The gap, or the lack of one, is the honest result of the runtime work.

The locking for this build is in section 4: one mutex per partition, an `io.h` wrapper that drops it during each blocking call, and a flusher thread per partition.

**Method rules**

- Use an open-loop load generator that sends on a schedule, so a slow reply does not hide later delays (coordinated omission). The test producer is closed-loop and is used for profiling only, never for published latency.
- Open at least 256 client connections in scaling runs. With few connections, `SO_REUSEPORT` hashing can pile them onto one shard, and the chart would measure hash luck. With 64 over 4 shards the busiest shard typically still gets about 20% more than average.
- Use a partition count that is a multiple of the shard count, and report requests handled per shard.
- Pin the load generator and the broker to separate cores, warm up first, and report the median of at least three runs with the spread.
- Record CPU used per core, not just throughput.
- Final numbers come from one real Linux machine with local NVMe, with its exact specs recorded in the results. Plot flamegraphs from `perf` for the one or two bottlenecks that get fixed.
- Every result states its hardware, kernel, file system and command line.

**Decisions left to measurement.** Start with the default and change it only when the named result says so. Record each outcome as a one-page note in `docs/decisions/`.

| Question | Default | Measure | Change if |
| --- | --- | --- | --- |
| Buffered or `O_DIRECT` writes | Buffered with `fdatasync` | `fio` with both, same block size, week 2 | Direct is clearly faster or steadier at p99 |
| Index by `pread` or `mmap` | `pread` into memory | Fetch p99 with cold segments, week 3 | Index memory becomes a real cost |
| Registered buffers | Off | Profile of the `io_uring` build, week 3 | Buffer mapping shows in the top costs |
| Wake-up by `eventfd` or `IORING_OP_MSG_RING` | `eventfd` | Forwarded against local produce latency, week 4 | Wake-ups dominate the gap |
| Pre-allocating segments | Off | `fdatasync` latency with and without `fallocate` | Sync p99 drops noticeably |
| Forwarding or direct routing | Forward to the owner | Core scaling at 1, 2, 4 and all shards | Forwarding limits scaling; then give each shard its own port |

**Benchmark machine and budget.** Open. See section 14.

## 12. Week plan and ownership

The month ends with a crash-tested, measured single-node broker, and each week closes with a gate that must pass before the next week’s features start. Saatwik owns storage and correctness. Sumukh owns the runtime, the network and the broker layer that joins them.

| Week | Saatwik | Sumukh | Gate |
| --- | --- | --- | --- |
| 1 | Batch codec with CRC32C and shared test vectors; blocking and recording backends; single-segment append, flush and read; slab and arena; topic config parser | `ucontext` coroutines behind one switch function, run queue, timers, events; `io_uring` socket loop and echo server; SPSC ring | Echo server holds 1,000 connections on one shard; append and read tests pass under ASan and UBSan |
| 2 | Index, segment roll, `meta`, recovery with the roll-state rules; simplest simulator; `kill -9` driver and checker | Frame parser, connections, in-flight limits; partition service with flusher and waiters; Produce, Fetch, ListOffsets, Metadata; C client; closed-loop test producer with many connections; buffer pool | A client produces and fetches over TCP, and the `kill -9` test runs end to end |
| 3 | Latency histogram first, then the full simulator with torn sectors, failed syncs and double crashes; planted-bug builds; fuzz targets and nightly run; open-loop load generator | `io_uring` file backend including the broken-link case; multiple shards, forwarding and wake-ups; `SIGUSR1` stats dump; hand-written context switch, aarch64 then x86-64 | Simulator finds no lost acknowledged write; every planted bug is caught; the `io_uring` build passes the suite with 1 and 4 shards |
| 4 | Minimal thread-per-connection build first; disk, fetch and recovery benchmarks; offsets file and `CommitOffset` storage; retention if time allows | `CommitOffset` handler; connection and core scaling, forwarding cost, charts and flamegraphs; long-poll fetch if time allows | A fresh clone reproduces every published number from commands in the README |

**Both, days 1 and 2:** settle the interfaces and formats in this document, merge the three headers and the format page, write `AGENTS.md`, set up CMake and CI. **Both, day 0:** run a small `liburing` read on both VMs and on a GitHub runner. **Both, week 2:** `fio` baseline and the first decision records. **Both, weeks 3 and 4:** profile and fix the top two bottlenecks, take final numbers on one Linux machine, then write the README, the architecture page and the demo (produce, `kill -9`, restart, verify).

**If week 1 runs late.** If there is no echo server by day 5, put `epoll` behind the same runtime calls and continue. The topic config parser can slip to the first day of week 2.

**If week 2 runs late.** Sumukh’s week 2 is the heaviest. Simplify in this order: the test producer, the C client (Produce and Fetch only), the buffer pool (a plain free list). Never simplify the partition service or the in-flight limits. File I/O still uses the blocking backend in week 2, so each `fsync` stalls the whole shard. That is expected; do not tune it.

**If week 3 runs late.** The hand-written context switch is the first thing Sumukh cuts, and `ucontext` keeps working behind the same function.

**Cut order if you fall behind overall.** Retention, then the offsets file and `CommitOffset`, then long-poll fetch, registered buffers, the hand-written context switch, and the `io_uring` file backend. Never cut the simulator, the benchmarks or the README. Replication stays after week 4.

## 13. Working rules

An agent may draft whole files. What matters is that each of you can explain every module in an interview: why it is built that way, what each invariant protects, and what breaks if a line is removed. The rules below keep that true, including for the half you did not write.

**Rules for the drafted and by-hand modules**

1. An agent may draft a whole file. Each draft comes with a short note: the main ideas, the invariant each part serves, and the questions an interviewer would ask about it.
2. The pull request names every drafted file or part.
3. Before it merges, the owner reads the draft, changes or extends something that matters (a check, an edge case, a test, or the fix for a planted bug), and explains the module with the code closed.
4. It merges only when the tests pass and the reviewer can explain the change back in two sentences.
5. Tests. The checker’s assertions and the invariant comments are always written by the two humans themselves. For the core durability modules (the batch codec, append, flush, `meta` and recovery), the tests must come from a different author than the code: a published or hardware reference, a different agent, or a human. An agent never writes both such a module and the checks that test it. For every other module, the same agent may write the code and the tests.

**Who writes what**

| Module | Owner | Writing |
| --- | --- | --- |
| Batch codec, CRC32C use, `plog`, segment, index, `meta`, recovery | Saatwik | Agent drafts; owner reworks and explains |
| Blocking, recording and fault backends; power-loss simulator | Saatwik | Agent drafts; owner reworks and explains |
| Checker assertions and invariant comments | Both | By hand |
| Planted-bug variants, latency histogram | Saatwik | Agent drafts; owner reworks and explains |
| Slab and arena allocators | Saatwik | Agent drafts; owner reworks and explains |
| Offsets file, `CommitOffset` storage, retention | Saatwik | Agent drafts; owner reworks and explains |
| Thread-per-connection comparison build | Saatwik | Agent drafts, minimal; owner reworks and explains |
| Open-loop load generator: scheduling and latency recording | Saatwik | Agent drafts; owner reworks and explains |
| Coroutine switch including assembly, run queue, timers, events | Sumukh | Agent drafts; owner reworks and explains |
| `io_uring` loop and file backend, SPSC ring, wake-up protocol, forwarding | Sumukh | Agent drafts; owner reworks and explains |
| Partition service (flusher and waiters), frame parser, connection limits | Sumukh | Agent drafts; owner reworks and explains |
| Produce, Fetch, ListOffsets, Metadata and CommitOffset handlers | Sumukh | Agent drafts; owner reworks and explains |
| Startup and shutdown order | Sumukh | Agent drafts; owner reworks and explains |
| Buffer pool | Sumukh | Agent drafts; owner reworks and explains; a plain free list if week 2 slips |
| Topic config parser, `logdump` | Saatwik | Agent may write; human reviews; the parser is fuzzed |
| C client library, `SIGUSR1` stats dump | Sumukh | Agent may write; human reviews |
| Test producer, `flock` and open-file limit setup | Sumukh | Agent may write |
| Fuzz target wrappers, `kill -9` driver glue, benchmark scripts, chart and flamegraph scripts | Saatwik | Agent may write |
| CMake, CI, unit-test scaffolding, `AGENTS.md`, README drafts | Both | Agent may write; the two of you decide every README claim |

**`AGENTS.md`** sits at the repo root and tells any agent: C11, GCC and Clang, `-Wall -Wextra -Werror`; the `rl_` name prefix; every call returns a result or `-errno`; little-endian field-by-field encoding, never struct casts; how to build and run each test layer; that dependencies point one way (broker uses net, storage and runtime; storage includes only `io.h`); which modules are drafted by an agent and which parts stay by hand, and the rules above; and that nothing in `include/ringlog/` changes without both owners’ approval after day 2.

`AGENTS.md` also carries the platform rules from section 1: Ubuntu 24.04 is the reference platform and CI runs on it; use only `liburing` 2.5 functions and kernel 6.8 features; no CMake newer than 3.28; zero warnings under both compiler sets; keep the repository and data inside the VM; publish no benchmark numbers from a MacBook.

**Repository layout**

```text
ringlog/
  AGENTS.md
  include/ringlog/ io.h plog.h rt.h proto.h client.h
  src/
    io/       blocking (Saatwik), recording (Saatwik), uring (Sumukh)
    storage/  batch, segment, index, meta, recovery, plog        Saatwik
    runtime/  shard, coroutine, uring loop, timers, ring         Sumukh
    mem/      slab, arena (Saatwik), buffer pool (Sumukh)
    net/      frame parser, connection, limits                   Sumukh
    broker/   routing, partition service, main                   Sumukh
              topic_config                                       Saatwik
    baseline/ thread-per-connection main                         Saatwik
    client/   C client library                                   Sumukh
  tools/      loadgen, test producer, logdump, crashdriver
  tests/      unit, stress, conformance, sim, crash, fuzz
  bench/      scripts, raw results, machine specs
  docs/       formats.md, protocol.md, decisions/, bugs.md
```

**Pull requests.** Dependencies point one way, and CI builds the storage tests without linking the runtime, which enforces it. Keep pull requests small, about one task from the week plan each. The other person reviews and merges, and neither of you merges your own code. Branch protection requires one review on `main`, and nobody pushes to it directly.

**Rhythm.** A short sync each day and a longer review on day 6 of each week.

## 14. README and open items

The README states eight limits, and one item is still open.

**Limits the README states**

- Under `interval` and `none`, offsets a consumer saw can be reassigned after a power cut, but never after `kill -9`. Unwritten data is never visible, and the page cache survives a killed process.
- Under `interval`, a power cut can lose everything acknowledged since the last completed sync started: one interval plus one sync.
- Bit rot between the last `meta` update and the end of the log looks like a crash tail and is truncated, and the discarded bytes are logged.
- `drop_cache` uses `posix_fadvise`, which is advisory.
- The simulator assumes a harsher disk than ext4 really is.
- With retention on, a deleted segment can return after a power cut or after `kill -9` at the wrong moment, so the log start can move backwards. A committed offset below the log start returns `OFFSET_OUT_OF_RANGE`, and the client must reset.

Two more limits go in the README: `STORAGE_FULL` does not prove a record is absent after a later power cut, and the visible end never moves backwards only while the broker runs.

**Open items**

- [ ] Benchmark machine and budget: borrow a Linux machine with local NVMe, or rent a bare-metal or local-NVMe instance. A Mac VM gives meaningless `fsync` numbers.
