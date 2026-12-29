# The modules of the standard library are made part of solv.
file(GLOB LIBRARY_MODULES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/std/*.slv)
set(LIBRARY_SOURCES ${CMAKE_CURRENT_BINARY_DIR}/library_sources.c)
add_custom_command(
    OUTPUT ${LIBRARY_SOURCES}
    COMMAND ${CMAKE_COMMAND} -DFOLDER=${CMAKE_SOURCE_DIR}/std -DOUT=${LIBRARY_SOURCES}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/embed_library.cmake
    DEPENDS ${LIBRARY_MODULES} ${CMAKE_CURRENT_SOURCE_DIR}/embed_library.cmake
)

set(
    SRC_FILES
        main.c
        bytecode.c
        value.c
        vm.c
        compiler.c
        modules.c
        scanner.c
        escapes.c
        numbers.c
        parser.c
        ast.c
        errors.c
        codegen.c
        constants.c
        globals.c
        checker.c
        check_base.c
        check_functions.c
        check_generics.c
        check_types.c
        check_values.c
        check_match.c
        check_modules.c
        types.c
        flow.c
        cases.c
        type_errors.c
        pool.c
        object.c
        heap.c
        memory.c
        table.c
        map.c
        equal.c
        debug.c
        utils.c
        repl.c
        index.c
        json.c
        lsp.c
        library.c
        library_files.c
        library_http.c
        library_net.c
        client.c
        library_lists.c
        library_maps.c
        library_math.c
        library_strings.c
        library_system.c
        library_tasks.c
        library_time.c
        tasks.c
        events.c
        input.c
        ${LIBRARY_SOURCES}
)

set(
    HEADER_FILES
        common.h
        instructions.h
        bytecode.h
        value.h
        vm.h
        compiler.h
        modules.h
        scanner.h
        escapes.h
        numbers.h
        parser.h
        ast.h
        errors.h
        codegen.h
        constants.h
        globals.h
        checker.h
        check_parts.h
        types.h
        flow.h
        cases.h
        type_errors.h
        pool.h
        object.h
        heap.h
        memory.h
        table.h
        map.h
        equal.h
        debug.h
        utils.h
        repl.h
        index.h
        json.h
        lsp.h
        library.h
        library_parts.h
        tasks.h
        client.h
        events.h
        input.h
)

# libcurl makes the requests of std.http. Only its headers are needed to build solv: it is
# loaded when a program makes its first request, so that no other program waits for it to load.
find_package(CURL REQUIRED)
set(CURL_PATH "")
foreach(library ${CURL_LIBRARIES})
    get_filename_component(real ${library} REALPATH)
    if(real MATCHES "\\.(so|dylib)(\\.[0-9]+)*$")
        set(CURL_PATH ${real})
        break()
    endif()
endforeach()

# Everything that is built from SRC_FILES
function(solv_target name)
    target_include_directories(${name} PRIVATE ${CURL_INCLUDE_DIRS})
    if(CURL_PATH)
        target_compile_definitions(${name} PRIVATE SOLV_CURL_PATH="${CURL_PATH}")
    endif()
    target_link_libraries(${name} m ${CMAKE_DL_LIBS})
endfunction()

add_executable(
    solv
        ${SRC_FILES}
        ${HEADER_FILES}
)

solv_target(solv)

# ── Tests, see also the root CMakeLists.txt ──

# solv that collects garbage before creating any object, so that one it forgets
# to mark is gone at once and not only in some long-running program
add_executable(solv_stress_gc ${SRC_FILES} ${HEADER_FILES})
target_compile_definitions(solv_stress_gc PRIVATE DEBUG_STRESS_GC)
solv_target(solv_stress_gc)

set(C_TEST_FILES ${SRC_FILES})
list(REMOVE_ITEM C_TEST_FILES main.c)
add_executable(gc_test ${CMAKE_SOURCE_DIR}/tests/gc_test.c ${C_TEST_FILES})
target_include_directories(gc_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
solv_target(gc_test)

add_executable(type_test ${CMAKE_SOURCE_DIR}/tests/type_test.c ${C_TEST_FILES})
target_include_directories(type_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
solv_target(type_test)

add_executable(limit_test ${CMAKE_SOURCE_DIR}/tests/limit_test.c ${C_TEST_FILES})
target_include_directories(limit_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
solv_target(limit_test)

add_executable(position_test ${CMAKE_SOURCE_DIR}/tests/position_test.c ${C_TEST_FILES})
target_include_directories(position_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
solv_target(position_test)

add_executable(number_test ${CMAKE_SOURCE_DIR}/tests/number_test.c ${C_TEST_FILES})
target_include_directories(number_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
solv_target(number_test)

add_executable(native_test ${CMAKE_SOURCE_DIR}/tests/native_test.c ${C_TEST_FILES})
target_include_directories(native_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
solv_target(native_test)

# Talks to solv's std.http over sockets, so it is built without solv's files
add_executable(http_test ${CMAKE_SOURCE_DIR}/tests/http_test.c)

# solv without the type checker, see tests/unchecked.c
add_executable(solv_unchecked ${CMAKE_SOURCE_DIR}/tests/unchecked.c ${C_TEST_FILES})
target_include_directories(solv_unchecked PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(solv_unchecked PRIVATE DEBUG_STRESS_GC)
solv_target(solv_unchecked)

# Kept out of bin/, which is for solv itself
set_target_properties(
    solv_stress_gc gc_test type_test limit_test position_test number_test native_test solv_unchecked http_test
    PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
)
