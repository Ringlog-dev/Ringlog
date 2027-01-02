/* tests/test_coro.c: context switch, run queue, rt_spawn and rt_yield. */
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include "ringlog/rt.h"
#include "coro.h"

#define CHECK(cond)                                                   \
  do {                                                                \
    if (!(cond)) {                                                    \
      fprintf(stderr, "%s:%d: failed: %s\n", __FILE__, __LINE__, #cond); \
      exit(1);                                                        \
    }                                                                 \
  } while (0)

static void run_all(void) {
  while (rt_sched_run_pass() > 0) {
  }
}

static void start(unsigned max) { CHECK(rt_sched_init(max) == 0); }

static void finish(void) {
  CHECK(rt_sched_alive() == 0);
  CHECK(rt_sched_destroy() == 0);
}

/* A record of who ran, in order. */
static char trace[64];
static void trace_add(char ch) {
  size_t n = strlen(trace);
  CHECK(n + 1 < sizeof trace);
  trace[n] = ch;
  trace[n + 1] = '\0';
}

static void three_steps(void *arg) {
  char ch = *(char *)arg;
  trace_add(ch);
  rt_yield();
  trace_add(ch);
  rt_yield();
  trace_add(ch);
}

static void test_take_turns(void) {
  char a = 'A', b = 'B';
  trace[0] = '\0';
  start(8);
  CHECK(rt_spawn(three_steps, &a) == 0);
  CHECK(rt_spawn(three_steps, &b) == 0);
  CHECK(trace[0] == '\0'); /* spawning runs nothing */
  run_all();
  CHECK(strcmp(trace, "ABABAB") == 0);
  finish();
}

static void add_child(void *arg) {
  (void)arg;
  trace_add('c');
}

static void parent(void *arg) {
  (void)arg;
  trace_add('p');
  CHECK(rt_spawn(add_child, NULL) == 0);
  trace_add('p'); /* the child has not run yet */
  rt_yield();
  trace_add('p');
}

static void sibling(void *arg) {
  (void)arg;
  trace_add('s');
}

static void test_spawn_is_fifo(void) {
  trace[0] = '\0';
  start(8);
  CHECK(rt_spawn(parent, NULL) == 0);
  CHECK(rt_spawn(sibling, NULL) == 0);
  run_all();
  /* The sibling was queued first, then the child, then the yielding parent. */
  CHECK(strcmp(trace, "ppscp") == 0);
  finish();
}

static void yields_n(void *arg) {
  for (int i = *(int *)arg; i > 0; i--) rt_yield();
  trace_add('.');
}

/* Coroutines leave the queue from different places while others stay in it. */
static void test_finish_at_different_times(void) {
  int n[4] = {1, 3, 0, 2};
  trace[0] = '\0';
  start(4);
  for (int round = 0; round < 3; round++) {
    for (int i = 0; i < 4; i++) CHECK(rt_spawn(yields_n, &n[i]) == 0);
    for (unsigned left = 3; left > 0; left--) {
      CHECK(rt_sched_run_pass() == left);
      CHECK(rt_sched_alive() == left);
    }
    CHECK(rt_sched_run_pass() == 0);
  }
  CHECK(strlen(trace) == 12);
  finish();
}

static struct coro *sleeper;

static void parks_once(void *arg) {
  (void)arg;
  trace_add('1');
  sleeper = rt_coro_self();
  rt_coro_park();
  trace_add('2');
}

static void wakes_it(void *arg) {
  (void)arg;
  trace_add('w');
  rt_coro_wake(sleeper);
  trace_add('w'); /* waking does not switch */
}

static void test_park_and_wake(void) {
  trace[0] = '\0';
  start(8);
  CHECK(rt_spawn(parks_once, NULL) == 0);
  CHECK(rt_sched_run_pass() == 0); /* parked, so nothing is ready */
  CHECK(rt_sched_alive() == 1);    /* but it still exists */
  CHECK(rt_sched_run_pass() == 0);
  CHECK(strcmp(trace, "1") == 0);

  CHECK(rt_spawn(wakes_it, NULL) == 0);
  CHECK(rt_sched_run_pass() == 1); /* woken, waiting for the next pass */
  CHECK(strcmp(trace, "1ww") == 0);
  CHECK(rt_sched_run_pass() == 0);
  CHECK(strcmp(trace, "1ww2") == 0);
  finish();
}

static void parks_twice(void *arg) {
  (void)arg;
  sleeper = rt_coro_self();
  trace_add('1');
  rt_coro_park();
  trace_add('2');
  rt_coro_park();
  trace_add('3');
}

/* Each wake resumes the coroutine once, up to its next park. */
static void test_park_twice(void) {
  trace[0] = '\0';
  start(1);
  CHECK(rt_spawn(parks_twice, NULL) == 0);
  run_all();
  CHECK(strcmp(trace, "1") == 0);
  rt_coro_wake(sleeper);
  run_all();
  CHECK(strcmp(trace, "12") == 0);
  rt_coro_wake(sleeper);
  run_all();
  CHECK(strcmp(trace, "123") == 0);
  finish();
}

static struct coro *pair[2];

static void parks_as(void *arg) {
  int i = *(int *)arg;
  trace_add(i == 0 ? 'a' : 'b');
  pair[i] = rt_coro_self();
  rt_coro_park();
  trace_add(i == 0 ? 'A' : 'B');
}

static void wakes_both(void *arg) {
  (void)arg;
  trace_add('w');
  rt_coro_wake(pair[1]);
  rt_coro_wake(pair[0]);
}

static void test_wake_order(void) {
  int first = 0, second = 1;
  trace[0] = '\0';
  start(8);
  CHECK(rt_spawn(parks_as, &first) == 0);
  CHECK(rt_spawn(parks_as, &second) == 0);
  CHECK(rt_sched_run_pass() == 0);
  CHECK(rt_spawn(wakes_both, NULL) == 0);
  run_all();
  CHECK(strcmp(trace, "abwBA") == 0); /* woken order, not parked order */
  finish();
}

static unsigned done;
static void keeps_locals(void *arg) {
  uint32_t seed = (uint32_t)(uintptr_t)arg;
  uint32_t local[256];
  double f = seed * 0.5;
  for (uint32_t i = 0; i < 256; i++) local[i] = seed * 1000 + i;
  for (int round = 0; round < 10; round++) {
    rt_yield();
    for (uint32_t i = 0; i < 256; i++) CHECK(local[i] == seed * 1000 + i);
    CHECK(f == seed * 0.5 + round);
    f += 1;
  }
  done++;
}

static void test_many_keep_their_locals(void) {
  done = 0;
  start(1000);
  for (uintptr_t i = 0; i < 1000; i++) {
    CHECK(rt_spawn(keeps_locals, (void *)i) == 0);
  }
  run_all();
  CHECK(done == 1000);
  finish();
}

static void count_run(void *arg) { ++*(int *)arg; }

static void test_limit(void) {
  int runs = 0, refused = 0;
  CHECK(rt_sched_init(0) == -EINVAL);
  start(2);
  CHECK(rt_sched_init(2) == -EINVAL);
  CHECK(rt_spawn(count_run, &runs) == 0);
  CHECK(rt_spawn(count_run, &runs) == 0);
  CHECK(rt_spawn(count_run, &refused) == -EAGAIN);
  CHECK(rt_sched_alive() == 2);
  CHECK(rt_sched_destroy() == -EBUSY);
  run_all();
  CHECK(runs == 2);
  CHECK(refused == 0);
  CHECK(rt_spawn(count_run, &runs) == 0); /* finished ones give their place back */
  run_all();
  CHECK(runs == 3);
  finish();
}

static void spawns_at_limit(void *arg) {
  trace_add('a');
  CHECK(rt_spawn(count_run, arg) == -EAGAIN);
  CHECK(rt_sched_alive() == 1); /* the refused one left nothing behind */
  trace_add('b');
  rt_yield();
  trace_add('c');
}

/* The caller counts towards the limit, and a refusal does not harm it. */
static void test_limit_from_inside(void) {
  int refused = 0;
  trace[0] = '\0';
  start(1);
  CHECK(rt_spawn(spawns_at_limit, &refused) == 0);
  run_all();
  CHECK(strcmp(trace, "abc") == 0);
  CHECK(refused == 0);
  finish();
}

static void retries_spawn(void *arg) {
  CHECK(rt_spawn(count_run, arg) == -EAGAIN);
  rt_yield(); /* the other coroutine finishes here and gives its place back */
  CHECK(rt_spawn(count_run, arg) == 0);
}

/* A refusal is temporary: the same caller succeeds once a place is free. */
static void test_retry_after_limit(void) {
  int runs = 0;
  start(2);
  CHECK(rt_spawn(retries_spawn, &runs) == 0);
  CHECK(rt_spawn(count_run, &runs) == 0);
  run_all();
  CHECK(runs == 2); /* the other coroutine and the retry, not the refused one */
  finish();
}

static bool stop_spinning;
static void spinner(void *arg) {
  (void)arg;
  while (!stop_spinning) rt_yield();
}

static void test_pass_is_bounded(void) {
  stop_spinning = false;
  alarm(30); /* an unbounded pass would hang here */
  start(1);
  CHECK(rt_spawn(spinner, NULL) == 0);
  for (int i = 0; i < 5; i++) CHECK(rt_sched_run_pass() == 1);
  stop_spinning = true;
  CHECK(rt_sched_run_pass() == 0);
  alarm(0);
  finish();
}

static int count_mappings(void) {
  FILE *f = fopen("/proc/self/maps", "r");
  CHECK(f != NULL);
  int lines = 0, ch;
  while ((ch = fgetc(f)) != EOF) lines += ch == '\n';
  fclose(f);
  return lines;
}

static void test_stacks_are_freed(void) {
  int runs = 0;
  start(1);
  CHECK(rt_spawn(count_run, &runs) == 0);
  run_all();
  int before = count_mappings();
  for (int i = 0; i < 2000; i++) {
    CHECK(rt_spawn(count_run, &runs) == 0);
    run_all();
  }
  CHECK(runs == 2001);
  CHECK(count_mappings() < before + 100);
  finish();
}

/* The page just below the stack must be mapped with no access. */
static void check_guard(void *arg) {
  (void)arg;
  void *volatile here_ptr = __builtin_frame_address(0);
  uintptr_t here = (uintptr_t)here_ptr;
  FILE *f = fopen("/proc/self/maps", "r");
  CHECK(f != NULL);
  char line[512], perms[5] = "", prev_perms[5] = "";
  unsigned long lo = 0, hi = 0, prev_hi = 0;
  bool found = false;
  while (!found && fgets(line, sizeof line, f)) {
    prev_hi = hi;
    memcpy(prev_perms, perms, sizeof perms);
    CHECK(sscanf(line, "%lx-%lx %4s", &lo, &hi, perms) == 3);
    found = here >= lo && here < hi;
  }
  fclose(f);
  CHECK(found);
  CHECK(strcmp(perms, "rw-p") == 0);
  CHECK(here - lo < RT_STACK_SIZE);
  CHECK(prev_hi == lo);
  CHECK(strcmp(prev_perms, "---p") == 0);
  done++;
}

static void test_guard_page(void) {
  done = 0;
  start(1);
  CHECK(rt_spawn(check_guard, NULL) == 0);
  run_all();
  CHECK(done == 1);
  finish();
}

#if !defined(RT_ASAN) && !defined(RT_TSAN)
/* Sanitizers reserve terabytes of address space, so they cannot run this one. */
static void test_out_of_memory(void) {
  pid_t pid = fork();
  CHECK(pid >= 0);
  if (pid == 0) {
    struct rlimit lim = {64u << 20, 64u << 20};
    CHECK(setrlimit(RLIMIT_AS, &lim) == 0);
    start(100000);
    int runs = 0, started = 0, rc;
    while ((rc = rt_spawn(count_run, &runs)) == 0) started++;
    CHECK(rc == -ENOMEM);
    CHECK(started > 0);
    CHECK(rt_sched_alive() == (unsigned)started);
    run_all();
    CHECK(runs == started);
    finish();
    _exit(0);
  }
  int status;
  CHECK(waitpid(pid, &status, 0) == pid);
  CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}
#endif

static void add_ten(void *arg) {
  int *sum = arg;
  for (int i = 0; i < 10; i++) {
    ++*sum;
    rt_yield();
  }
}

static void *one_shard(void *arg) {
  (void)arg;
  int sum = 0; /* shared by this thread's coroutines, with no lock */
  start(100);
  for (int i = 0; i < 100; i++) CHECK(rt_spawn(add_ten, &sum) == 0);
  run_all();
  CHECK(sum == 1000);
  finish();
  return NULL;
}

static void test_threads_are_independent(void) {
  pthread_t t[4];
  for (int i = 0; i < 4; i++) CHECK(pthread_create(&t[i], NULL, one_shard, NULL) == 0);
  for (int i = 0; i < 4; i++) CHECK(pthread_join(t[i], NULL) == 0);
}

int main(void) {
  test_take_turns();
  test_spawn_is_fifo();
  test_finish_at_different_times();
  test_park_and_wake();
  test_wake_order();
  test_park_twice();
  test_many_keep_their_locals();
  test_limit();
  test_limit_from_inside();
  test_retry_after_limit();
  test_pass_is_bounded();
  test_stacks_are_freed();
  test_guard_page();
#if !defined(RT_ASAN) && !defined(RT_TSAN)
  test_out_of_memory();
#endif
  test_threads_are_independent();
  puts("test_coro: all passed");
  return 0;
}
