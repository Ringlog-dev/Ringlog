/* src/runtime/ctx.h: one saved execution context, and the switch between two.
 *
 * Internal to the runtime. Every coroutine switch in Ringlog goes through
 * rt_ctx_switch, and the sanitizer annotations live only in ctx.c. In week 3
 * the assembly version replaces the ucontext calls in ctx.c and nothing else.
 */
#ifndef RINGLOG_RUNTIME_CTX_H
#define RINGLOG_RUNTIME_CTX_H

#include <stdbool.h>
#include <stddef.h>
#include <ucontext.h>

#if defined(__SANITIZE_ADDRESS__)
#define RT_ASAN 1
#endif
#if defined(__SANITIZE_THREAD__)
#define RT_TSAN 1
#endif
#if defined(__has_feature)
#if __has_feature(address_sanitizer) && !defined(RT_ASAN)
#define RT_ASAN 1
#endif
#if __has_feature(thread_sanitizer) && !defined(RT_TSAN)
#define RT_TSAN 1
#endif
#endif

struct rt_ctx {
  ucontext_t uc;
  void (*entry)(void);
  void *stack_lo; /* lowest usable address */
  size_t stack_size;
  void *asan_fake_stack; /* used only under ASan */
  void *tsan_fiber;      /* used only under TSan */
};

/* Describes the stack the caller is already running on. */
void rt_ctx_init_thread(struct rt_ctx *c);

/* Prepares c so that the first switch to it calls entry() on the given stack.
 * entry must never return: it ends with rt_ctx_switch(..., true). */
void rt_ctx_init(struct rt_ctx *c, void *stack_lo, size_t stack_size,
                 void (*entry)(void));

/* Saves the running context in from and resumes to. Returns when something
 * switches back to from. If from_exits is true, it never returns. */
void rt_ctx_switch(struct rt_ctx *from, struct rt_ctx *to, bool from_exits);

/* Releases what rt_ctx_init set up, before the stack is unmapped. Never call it
 * on the running context. */
void rt_ctx_destroy(struct rt_ctx *c);

#endif /* RINGLOG_RUNTIME_CTX_H */
