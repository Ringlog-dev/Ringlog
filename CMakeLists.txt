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

# Every public header and every internal codec header must compile on its own.
# One generated .c file per header includes it first and nothing else, so a header
# that forgets an #include of its own fails here and not in some later file.
file(GLOB rl_public_headers CONFIGURE_DEPENDS
     RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}/include
     ${CMAKE_CURRENT_SOURCE_DIR}/include/ringlog/*.h)
file(GLOB rl_internal_headers CONFIGURE_DEPENDS
     RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}/src
     ${CMAKE_CURRENT_SOURCE_DIR}/src/*/*.h)
set(rl_header_check_sources "")
foreach(hdr IN LISTS rl_public_headers rl_internal_headers)
  string(MAKE_C_IDENTIFIER "${hdr}" hdr_id)
  set(hdr_src ${CMAKE_BINARY_DIR}/header_check/${hdr_id}.c)
  file(GENERATE OUTPUT ${hdr_src} CONTENT "#include <${hdr}>\n")
  list(APPEND rl_header_check_sources ${hdr_src})
endforeach()
if(rl_header_check_sources)
  add_library(rl_header_check OBJECT ${rl_header_check_sources})
  target_link_libraries(rl_header_check PRIVATE rl_warnings rl_headers)
  target_include_directories(rl_header_check PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
endif()

# Codec tests. Each one is a plain program that exits non-zero on failure.
foreach(t endian crc32c)
  add_executable(test_${t} tests/test_${t}.c)
  target_link_libraries(test_${t} PRIVATE rl_warnings rl_headers)
  target_include_directories(test_${t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  add_test(NAME ${t} COMMAND test_${t})
endforeach()

# Dependencies point one way. When code exists, the layers are:
#   rl_storage  -> rl_headers only        (includes io.h, never rt.h)
#   rl_runtime  -> rl_headers, liburing
#   rl_net      -> rl_runtime
#   rl_broker   -> rl_storage, rl_runtime, rl_net
# Storage tests link rl_storage without rl_runtime; that is how CI enforces the rule.
# Each module adds its own add_library and add_test lines in the pull request that adds it.

# The coroutine runtime. liburing is linked here once the socket loop lands.
find_package(Threads REQUIRED)
add_library(rl_runtime STATIC src/runtime/ctx.c src/runtime/coro.c)
target_include_directories(rl_runtime PRIVATE src/runtime)
target_link_libraries(rl_runtime PUBLIC rl_headers PRIVATE rl_warnings)

add_executable(test_coro tests/test_coro.c)
target_include_directories(test_coro PRIVATE src/runtime)
target_link_libraries(test_coro PRIVATE rl_runtime rl_warnings Threads::Threads)
add_test(NAME coro COMMAND test_coro)
