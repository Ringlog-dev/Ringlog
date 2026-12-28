cmake_minimum_required(VERSION 3.28)
project(ringlog VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Sanitizer builds: -DRL_SANITIZE=address | thread | undefined | address,undefined
# Build TSan with Clang, not GCC (see AGENTS.md).
set(RL_SANITIZE "" CACHE STRING "Sanitizers to enable")

add_library(rl_warnings INTERFACE)
target_compile_options(rl_warnings INTERFACE -Wall -Wextra -Werror)
target_compile_definitions(rl_warnings INTERFACE _GNU_SOURCE)
if(RL_SANITIZE)
  target_compile_options(rl_warnings INTERFACE -fsanitize=${RL_SANITIZE} -fno-sanitize-recover=all -fno-omit-frame-pointer -g)
  target_link_options(rl_warnings INTERFACE -fsanitize=${RL_SANITIZE})
endif()

# Public headers: io.h, plog.h, rt.h, proto.h, client.h (added on day 1).
add_library(rl_headers INTERFACE)
target_include_directories(rl_headers INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)

enable_testing()

# Dependencies point one way. When code exists, the layers are:
#   rl_storage  -> rl_headers only        (includes io.h, never rt.h)
#   rl_runtime  -> rl_headers, liburing
#   rl_net      -> rl_runtime
#   rl_broker   -> rl_storage, rl_runtime, rl_net
# Storage tests link rl_storage without rl_runtime; that is how CI enforces the rule.
# Each module adds its own add_library and add_test lines in the pull request that adds it.
