/* src/runtime/ctx.c: the one context switch, built on ucontext. */
#include "ctx.h"

#include <stdlib.h>
#include <string.h>

#ifdef RT_ASAN
#include <sanitizer/common_interface_defs.h>
#endif
#ifdef RT_TSAN
#include <sanitizer/tsan_interface.h>
#endif

/* The two sides of the switch in progress. The side that wakes up needs to know
 * who it is (on its first run) and who it came from (for ASan). */
static _Thread_local struct rt_ctx *t_from;
static _Thread_local struct rt_ctx *t_to;

/* Runs on the new stack, right after every switch. */
static void switch_finished(struct rt_ctx *self) {
#ifdef RT_ASAN
  /* ASan also reports the stack we left. That is how the thread's own stack
   * bounds become known before anything switches back to it. */
  const void *lo;
  size_t size;
  __sanitizer_finish_switch_fiber(self->asan_fake_stack, &lo, &size);
  t_from->stack_lo = (void *)lo;
  t_from->stack_size = size;
#else
  (void)self;
#endif
}

static void first_run(void) {
  struct rt_ctx *self = t_to;
  switch_finished(self);
  self->entry();
  abort(); /* entry returned: there is nothing to return to */
}

void rt_ctx_init_thread(struct rt_ctx *c) {
  memset(c, 0, sizeof *c);
#ifdef RT_TSAN
  c->tsan_fiber = __tsan_get_current_fiber();
#endif
}

void rt_ctx_init(struct rt_ctx *c, void *stack_lo, size_t stack_size,
                 void (*entry)(void)) {
  memset(c, 0, sizeof *c);
  c->entry = entry;
  c->stack_lo = stack_lo;
  c->stack_size = stack_size;

  if (getcontext(&c->uc) != 0) abort();
  c->uc.uc_stack.ss_sp = stack_lo;
  c->uc.uc_stack.ss_size = stack_size;
  c->uc.uc_link = NULL;
  /* makecontext can only pass ints, so first_run finds itself through t_to. */
  makecontext(&c->uc, first_run, 0);

#ifdef RT_TSAN
  c->tsan_fiber = __tsan_create_fiber(0);
#endif
}

void rt_ctx_switch(struct rt_ctx *from, struct rt_ctx *to, bool from_exits) {
  t_from = from;
  t_to = to;

#ifdef RT_ASAN
  /* NULL tells ASan that from is finished, so it frees its fake stack. */
  __sanitizer_start_switch_fiber(from_exits ? NULL : &from->asan_fake_stack,
                                 to->stack_lo, to->stack_size);
#endif
#ifdef RT_TSAN
  __tsan_switch_to_fiber(to->tsan_fiber, 0);
#endif

  if (swapcontext(&from->uc, &to->uc) != 0) abort();

  /* Running again: some later switch chose from as its target. */
  if (from_exits) abort();
  switch_finished(from);
}

void rt_ctx_destroy(struct rt_ctx *c) {
#ifdef RT_TSAN
  __tsan_destroy_fiber(c->tsan_fiber);
#endif
  (void)c;
}
