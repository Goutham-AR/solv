cmake_minimum_required(VERSION 3.20)

project(
    solv
    DESCRIPTION "A Programming Language"
    LANGUAGES C
    VERSION 0.1.0
)

set(CMAKE_C_STANDARD 11)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/bin")

# prevent in-source build
if(${CMAKE_SOURCE_DIR} STREQUAL ${CMAKE_BINARY_DIR})
    message(FATAL_ERROR “In-source build detected!”)
endif()


add_subdirectory(src)

enable_testing()
add_test(
    NAME golden
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_tests.sh $<TARGET_FILE:solv> $<TARGET_FILE:solv_unchecked>
)
add_test(
    NAME golden_stress_gc
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/tests/run_tests.sh $<TARGET_FILE:solv_stress_gc>
)
add_test(NAME gc COMMAND gc_test)
add_test(NAME types COMMAND type_test)
add_test(NAME limits COMMAND limit_test)
add_test(NAME positions COMMAND position_test)
add_test(NAME numbers COMMAND number_test)
add_test(NAME natives COMMAND native_test)
add_test(NAME http COMMAND http_test $<TARGET_FILE:solv>)
add_test(NAME http_https COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/tests/http_https.sh $<TARGET_FILE:solv>)
set_tests_properties(http_https PROPERTIES SKIP_RETURN_CODE 77)

# src/events.c has one half for kqueue and one for epoll, and a build only compiles the
# half of its own system. zig cc has the headers of both, so both halves are compiled
# here, with no warning allowed. Without zig, there is no such test.
find_program(ZIG zig)
if(ZIG)
    foreach(target x86_64-linux-gnu aarch64-macos)
        add_test(
            NAME events_${target}
            COMMAND ${ZIG} cc -target ${target} -std=c11 -Wall -Wextra -Wpedantic -Werror
                    -c ${CMAKE_CURRENT_SOURCE_DIR}/src/events.c -o ${CMAKE_CURRENT_BINARY_DIR}/events_${target}.o
        )
    endforeach()
endif()
