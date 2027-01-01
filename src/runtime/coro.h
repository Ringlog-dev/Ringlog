/* src/runtime/coro.h: one shard's coroutine scheduler.
 *
 * Internal to the runtime. rt_spawn and rt_yield are declared in ringlog/rt.h.
 * All state is thread-local: a coroutine is created, run and freed on one
 * thread, so nothing here needs a lock or an atomic.
 */
#ifndef RINGLOG_RUNTIME_CORO_H
#define RINGLOG_RUNTIME_CORO_H

#include "ctx.h"

#if defined(RT_ASAN) || defined(RT_TSAN)
#define RT_STACK_SIZE ((size_t)256 * 1024)
#else
#define RT_STACK_SIZE ((size_t)64 * 1024)
#endif

/* Sets up the calling thread's scheduler. max_coros is the most coroutines that
 * may be alive at once; rt_spawn returns -EAGAIN beyond it. Returns 0, or
 * -EINVAL if max_coros is 0 or the scheduler is already set up. */
int rt_sched_init(unsigned max_coros);

/* Runs every coroutine that is ready now, once each, and returns how many are
 * ready afterwards. Coroutines that yield or are spawned during the pass wait
 * for the next one, so the shard loop always gets back to polling for I/O. */
unsigned rt_sched_run_pass(void);

/* Coroutines that have been spawned and have not finished. */
unsigned rt_sched_alive(void);

struct coro;

/* The running coroutine, or NULL on the shard loop. */
struct coro *rt_coro_self(void);

/* Suspends the running coroutine until rt_coro_wake is called on it. */
void rt_coro_park(void);

/* Makes a parked coroutine ready. Same shard only. Does not switch to it. */
void rt_coro_wake(struct coro *c);

/* Returns 0, or -EBUSY if any coroutine is still alive. */
int rt_sched_destroy(void);

#endif /* RINGLOG_RUNTIME_CORO_H */
