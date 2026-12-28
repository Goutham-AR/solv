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
