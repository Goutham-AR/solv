#ifndef SOLV_COMMON_H
#define SOLV_COMMON_H

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <assert.h>
#include <stdbool.h>

typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;

/* #define DEBUG_PRINT_BYTECODE */
/* #define TRACE_VM_EXECUTION   */
/* #define DEBUG_STRESS_GC      */ /* collect garbage before creating any object */

typedef enum {
    RESULT_OK,
    RESULT_COMPILE_ERROR,
    RESULT_RUNTIME_ERROR
} Result;

/* DEBUG_BREAK is intentionally left empty (matches original behaviour) */
#define DEBUG_BREAK()

/*
 * For functions that the loop of the VM rarely calls. As a part of it, they would take
 * registers from the instructions that run all the time.
 */
#if defined(__GNUC__) || defined(__clang__)
#define KEEP_APART __attribute__((noinline))
#else
#define KEEP_APART
#endif

/* For a function that is copied into each place that calls it, so that each copy can be made for its own arguments. */
#if defined(__GNUC__) || defined(__clang__)
#define COPY_INTO_CALLER inline __attribute__((always_inline))
#else
#define COPY_INTO_CALLER inline
#endif

#endif /* SOLV_COMMON_H */
