/* ringlog/rt.h: the thread-per-core coroutine runtime. Owner: Sumukh.
 *
 * Declarations and contract comments only. Where a comment here and section 4
 * of docs/spec.md differ, the spec wins.
 *
 * Every call returns a result or -errno unless noted. Coroutine stacks are
 * 64 KiB (256 KiB under sanitizers), so callers keep locals small.
 *
 * Shutdown rules (spec section 10):
 *  - After rt_stop, a loop must not wait without a timeout unless something is
 *    guaranteed to signal it, and must never loop without suspending.
 *  - While connections remain on any shard, a flusher keeps flushing and waits
 *    with rt_event_wait_timeout. It does the final flush and close only when
 *    rt_stopping() is true AND connections on all shards are gone.
 *  Later waits suspend normally after rt_stop, so the risk of waiting is a
 *  hang, not a spin. Skipping a wait because rt_stopping() is true is what
 *  spins and starves the connections being drained.
 */
#ifndef RINGLOG_RT_H
#define RINGLOG_RT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <sys/uio.h>

/* After rt_stop, rt_send_all keeps working for this long, then returns
 * -ECANCELED. */
#define RL_SHUTDOWN_GRACE_MS 2000

/* Largest n accepted by rt_send_all. */
#define RL_SEND_MAX_IOV 16

struct rt_waiter;
struct rt_event { struct rt_waiter *head, *tail; };

struct rt_msg {
  /* Runs on the target shard. Must not suspend. May call rt_spawn: the new
   * coroutine runs after the handler returns. */
  void (*handler)(struct rt_msg *m);
  /* Link for the sender's overflow list, so rt_shard_send never needs malloc.
   * Owned by the runtime while the message is in flight. */
  struct rt_msg *next;
  /* payload fields follow */
};

/* Starts the pinned shard threads. Returns once all shards are set up: 0, or
 * -EINVAL, -ENOMEM, -EAGAIN or another -errno. On failure it stops and joins
 * whatever started. It does NOT wait for init_fn.
 * init_fn runs as each shard's first coroutine and may suspend. No init_fn
 * starts until every shard's setup has succeeded, so "recover all, then
 * listen" is a broker-level barrier built on top.
 * Blocks SIGTERM, SIGUSR1 and SIGINT in the calling thread before creating
 * shards and leaves them blocked. */
int rt_run(unsigned shards, void (*init_fn)(unsigned shard));

/* Thread-safe and idempotent. Asks every shard to finish and wakes every event
 * waiter once; later waits work normally. */
void rt_stop(void);

/* True once rt_stop has been called. */
bool rt_stopping(void);

/* Main thread only, once per rt_run, after rt_run returned 0; otherwise
 * -EINVAL. Blocks until rt_stop has been called, no coroutine is alive on any
 * shard and every sent message has been handled. Then joins the shard threads,
 * frees the runtime and returns 0. rt_run may then be called again, and it
 * resets rt_stopping() to false. */
int rt_join(void);

/* Main thread only: plain sigwait on SIGTERM, SIGUSR1 and SIGINT (SIGINT is
 * treated like SIGTERM). Returns 0 and sets *signo, or -EINVAL if called from
 * a shard or before rt_run. Never -ECANCELED.
 * A fatal storage error does not go through rt_stop: the shard logs with
 * unbuffered write(2) and calls _exit(1). */
int rt_wait_signal(int *signo);

unsigned rt_shard_id(void);

/* Starts fn(arg) on the current shard. Returns 0, -ENOMEM (no stack) or
 * -EAGAIN (per-shard limit). The new coroutine runs only after the caller
 * suspends or yields, in FIFO order. On success the coroutine owns arg; on
 * failure the caller keeps it. Callable from a message handler. Still allowed
 * after rt_stop. */
int rt_spawn(void (*fn)(void *), void *arg);

void rt_yield(void);
/* rt_stop does not cut a sleep short, so keep sleeps brief. */
void rt_sleep_ms(uint32_t ms);

/* A signal wakes every coroutine waiting at that moment and is not remembered,
 * so callers recheck their condition in a loop. rt_stop wakes every waiter
 * once, and later waits suspend normally. File I/O is never cancelled. */
void rt_event_wait(struct rt_event *e);
int  rt_event_wait_timeout(struct rt_event *e, uint32_t ms); /* 0 if signalled or woken by rt_stop, -ETIMEDOUT otherwise */
void rt_event_signal(struct rt_event *e);                    /* same shard only */

/* Returns a non-blocking, close-on-exec fd, or -errno. After rt_stop it
 * returns -ECANCELED at once. On -EMFILE the accept loop must sleep before
 * retrying. */
int rt_accept(int listen_fd);

/* A single receive. Returns 1 to len bytes, 0 for EOF, or -errno.
 * len == 0 or timeout_ms == 0 is -EINVAL. -ETIMEDOUT only if no bytes
 * arrived: data racing with a timeout wins, and data and an error never come
 * together. The timeout is per call, so a slow-drip client can hold a frame
 * open: this limitation is accepted. After rt_stop it returns -ECANCELED at
 * once, unless the receive had already completed: then its result is
 * returned. Once rt_recv returns, for any reason, the kernel no longer uses
 * buf. */
ssize_t rt_recv(int fd, void *buf, size_t len, uint32_t timeout_ms);

/* Sends the full count (the sum of the iov lengths) or returns a negative
 * error, never a partial count. No MSG_WAITALL.
 *  - n must be 1 to RL_SEND_MAX_IOV, else -EINVAL. The runtime copies the iov,
 *    so the caller's array is untouched, but the buffers must stay valid until
 *    return.
 *  - stall_ms is time without progress; 0 is -EINVAL. After any error except
 *    -EINVAL, part of the data may have been sent: the amount is not reported
 *    and the caller closes the connection.
 *  - No SIGPIPE: -EPIPE or -ECONNRESET.
 *  - One sender per fd at a time.
 *  - After rt_stop it keeps working for RL_SHUTDOWN_GRACE_MS, then returns
 *    -ECANCELED. */
ssize_t rt_send_all(int fd, const struct iovec *iov, int n, uint32_t stall_ms);

/* Always releases the fd, even on error. No other coroutine may be suspended
 * on it: a reader and writer sharing an fd use shutdown(fd, SHUT_RDWR) to wake
 * the other, and the last one out closes. */
int rt_close(int fd);

/* Never blocks and never allocates. Callable only from a shard: main is not a
 * shard. The target must be another shard: for its own shard the caller does
 * the work directly. Still allowed after rt_stop. For SIGUSR1, main bumps an atomic counter that a coroutine on each
 * shard polls. */
void rt_shard_send(unsigned shard, struct rt_msg *m);

#endif /* RINGLOG_RT_H */
