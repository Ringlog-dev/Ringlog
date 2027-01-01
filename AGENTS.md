# AGENTS.md

Instructions for any coding agent working in this repository. The specification is `docs/spec.md`. Where anything here and the specification differ, the specification wins.

## What this is

Ringlog is a single-node, durable, partitioned commit-log broker in C. Two people own it: Saatwik owns storage and correctness, Sumukh owns the runtime, the network and the broker layer.

## Language and build

- C11, GCC and Clang, CMake 3.28 or older features only, Ninja.
- `-Wall -Wextra -Werror`. Zero warnings under both compilers.
- Platform: Linux only. Ubuntu 24.04 is the reference platform and CI runs on it.
- Use only `liburing` 2.5 functions and kernel 6.8 features.
- Keep the repository and any data directories inside the VM, never in a folder shared with macOS.
- Publish no benchmark numbers taken on a MacBook or from a VM.

```bash
cmake -S . -B build -G Ninja -DCMAKE_C_COMPILER=gcc      # or clang
cmake --build build
ctest --test-dir build --output-on-failure
```

Sanitizer builds: add `-DRL_SANITIZE=address,undefined`, or `-DRL_SANITIZE=thread`. Build ThreadSanitizer with Clang: it does not model standalone fences, and GCC warns about them.

## Code conventions

- Public names start with `rl_`, and storage names with `plog_`, runtime names with `rt_`.
- Every function that can fail returns a result or `-errno`. No `errno` reads after the fact.
- On-disk and wire formats are little-endian, encoded field by field. Never cast a struct to bytes, and never write a struct with `fwrite`.
- Storage code reaches the disk only through `io.h`. It never calls `open`, `pwrite` or `fsync` directly.
- `plog` returns `-ENOSPC` or `-EDQUOT` for recoverable write errors and `-EIO` for fatal ones, including every failed sync. The broker exits on `-EIO`. A bad read is `-EBADMSG` or `-ERANGE`, never `-EIO`.

## Dependencies point one way

The broker uses net, storage and runtime. Storage includes only `io.h`. It never includes `rt.h` or anything from `src/runtime/`. CI builds the storage tests without linking the runtime, which enforces this. Do not add a link dependency that breaks it.

## Headers are frozen after day 2

Nothing in `include/ringlog/` changes without both owners' approval on the pull request. Format changes in `docs/formats.md` and `docs/protocol.md` need the same approval.

## Who writes what

The module ownership table is in section 13 of `docs/spec.md`. Modules marked "Agent drafts" may be generated as whole files, and the owner reworks and explains them under the rules below. Modules marked "By hand" are written by the humans. Modules marked "Agent may write" can be generated, and a human still reviews them.

## Rules for the drafted and by-hand modules

1. An agent may draft a whole file. Each draft comes with a short note: the main ideas, the invariant each part serves, and the questions an interviewer would ask about it.
2. The pull request names every drafted file or part.
3. Before it merges, the owner reads the draft, changes or extends something that matters (a check, an edge case, a test, or the fix for a planted bug), and explains the module with the code closed.
4. It merges only when the tests pass and the reviewer can explain the change back in two sentences.
5. Tests. The checker's assertions and the invariant comments are always written by the two humans themselves. For the core durability modules (the batch codec, append, flush, `meta` and recovery), the tests must come from a different author than the code: a published or hardware reference, a different agent, or a human. An agent never writes both such a module and the checks that test it. For every other module, the same agent may write the code and the tests.

## Git and pull requests

- Agents do not commit, push or change repository settings without explicit permission from a human.
- Keep each pull request small, about one task from the week plan.
- The other person reviews and merges. Nobody merges their own code, and nobody pushes to `main`.
- Commits use GitHub noreply addresses. The repository is public.

## Test layers

Unit, stress, conformance, simulator, crash (`kill -9`) and fuzz tests live under `tests/`. The commands for each layer are added to this file when the layer is first built.
