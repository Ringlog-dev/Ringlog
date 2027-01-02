/* src/runtime/coro.c: coroutine stacks, the run queue, rt_spawn and rt_yield. */
#include "coro.h"

#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

#include "ringlog/rt.h"

struct coro {
  struct rt_ctx ctx;
  struct coro *next; /* run queue link */
  void (*fn)(void *);
  void *arg;
  void *map; /* guard page, then the stack */
  size_t map_size;
  bool finished;
  bool parked;
};

struct sched {
  struct rt_ctx ctx; /* the shard loop, on the thread's own stack */
  struct coro *current;
  struct coro *head, *tail;
  unsigned ready;
  unsigned alive;
  unsigned max_coros; /* 0 means not set up */
};

static _Thread_local struct sched t_sched;

/* Invariant: a coroutine is never in the run queue twice. It has one next
 * pointer, so a second push would overwrite it and lose the coroutines behind
 * it. New ones join at the tail, so everyone runs in the order they joined. */
static void ready_push(struct sched *s, struct coro *c) {
  c->next = NULL;
  if (s->tail) {
    s->tail->next = c;
  } else {
    s->head = c;
  }
  s->tail = c;
  s->ready++;
}

static struct coro *ready_pop(struct sched *s) {
  struct coro *c = s->head;
  s->head = c->next;
  if (!s->head) s->tail = NULL;
  s->ready--;
  return c;
}

static int stack_map(struct coro *c) {
  size_t guard = (size_t)sysconf(_SC_PAGESIZE);
  size_t size = guard + RT_STACK_SIZE;
  void *p = mmap(NULL, size, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_STACK, -1, 0);
  if (p == MAP_FAILED) return -ENOMEM;
  /* Stacks grow down, so the guard is the lowest page. */
  if (mprotect(p, guard, PROT_NONE) != 0) {
    munmap(p, size);
    return -ENOMEM;
  }
  c->map = p;
  c->map_size = size;
  return 0;
}

/* The first and last thing every coroutine runs. */
static void coro_main(void) {
  struct sched *s = &t_sched;
  struct coro *self = s->current;
  self->fn(self->arg);
  self->finished = true;
  rt_ctx_switch(&self->ctx, &s->ctx, true);
}

/* Only the shard loop may call this. A finished coroutine is still standing on
 * its own stack, so unmapping it there would crash on the next instruction that
 * touches the stack. */
static void coro_free(struct sched *s, struct coro *c) {
  rt_ctx_destroy(&c->ctx);
  munmap(c->map, c->map_size);
  free(c);
  s->alive--;
}

int rt_sched_init(unsigned max_coros) {
  struct sched *s = &t_sched;
  if (max_coros == 0 || s->max_coros != 0) return -EINVAL;
  *s = (struct sched){.max_coros = max_coros};
  rt_ctx_init_thread(&s->ctx);
  return 0;
}

int rt_sched_destroy(void) {
  struct sched *s = &t_sched;
  if (s->alive != 0) return -EBUSY;
  s->max_coros = 0;
  return 0;
}

unsigned rt_sched_alive(void) { return t_sched.alive; }

int rt_spawn(void (*fn)(void *), void *arg) {
  struct sched *s = &t_sched;
  assert(s->max_coros != 0 && "rt_spawn called off a shard");
  assert(fn != NULL);
  if (s->alive >= s->max_coros) return -EAGAIN;

  struct coro *c = calloc(1, sizeof *c);
  if (!c) return -ENOMEM;
  int rc = stack_map(c);
  if (rc != 0) {
    free(c);
    return rc;
  }
  c->fn = fn;
  c->arg = arg;
  char *stack_lo = (char *)c->map + (c->map_size - RT_STACK_SIZE);
  rt_ctx_init(&c->ctx, stack_lo, RT_STACK_SIZE, coro_main);

  s->alive++;
  ready_push(s, c);
  return 0;
}

void rt_yield(void) {
  struct sched *s = &t_sched;
  struct coro *self = s->current;
  assert(self != NULL && "rt_yield called outside a coroutine");
  ready_push(s, self);
  rt_ctx_switch(&self->ctx, &s->ctx, false);
}

struct coro *rt_coro_self(void) { return t_sched.current; }

void rt_coro_park(void) {
  struct sched *s = &t_sched;
  struct coro *self = s->current;
  assert(self != NULL && "rt_coro_park called outside a coroutine");
  self->parked = true;
  rt_ctx_switch(&self->ctx, &s->ctx, false);
}

void rt_coro_wake(struct coro *c) {
  assert(c->parked && "rt_coro_wake on a coroutine that is not parked");
  c->parked = false;
  ready_push(&t_sched, c);
}

unsigned rt_sched_run_pass(void) {
  struct sched *s = &t_sched;
  assert(s->current == NULL && "rt_sched_run_pass called from a coroutine");

  /* Take the count once, before running anything. A coroutine that keeps
   * yielding rejoins the queue each time, so waiting for an empty queue could
   * take forever and the shard would stop checking for I/O. */
  for (unsigned n = s->ready; n > 0; n--) {
    struct coro *c = ready_pop(s);
    s->current = c;
    rt_ctx_switch(&s->ctx, &c->ctx, false);
    s->current = NULL;
    if (c->finished) coro_free(s, c);
  }
  return s->ready;
}
