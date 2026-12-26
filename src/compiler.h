#ifndef SOLV_COMPILER_H
#define SOLV_COMPILER_H

#include "common.h"
#include "scanner.h"
#include "object.h"

#define LOCALS_MAX (UINT8_MAX + 1)

typedef struct {
    Token name;
    int   depth;
} Local;

/* State of one function being compiled. Nested functions link to the one around them. */
typedef struct Compiler {
    struct Compiler* enclosing;
    ObjFunction*     function;
    Local            locals[LOCALS_MAX]; /* same order as the function's stack slots */
    int              local_count;
    int              scope_depth;
} Compiler;

/* Returns the top-level script as a function owned by `heap`, or NULL on error. */
ObjFunction* compile(Heap* heap, const char* source);

#endif /* SOLV_COMPILER_H */
