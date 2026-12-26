#ifndef SOLV_COMPILER_H
#define SOLV_COMPILER_H

#include "common.h"
#include "scanner.h"
#include "object.h"

#define LOCALS_MAX (UINT8_MAX + 1)

typedef struct {
    Token name;
    int   depth;
    int   slot;        /* position in the function's part of the stack */
    bool  initialized; /* false while its own initializer is being compiled */
} Local;

/* State of one function being compiled. Nested functions link to the one around them. */
typedef struct Compiler {
    struct Compiler* enclosing;
    ObjFunction*     function;
    Local            locals[LOCALS_MAX];
    int              local_count;
    int              scope_depth;
    /*
     * How many values the function has on the stack at this point in the code.
     * A local can be declared in the middle of an expression, above values that
     * are still waiting, so its slot comes from here and not from local_count.
     */
    int              stack_height;
} Compiler;

/* Returns the top-level script as a function owned by `heap`, or NULL on error. */
ObjFunction* compile(Heap* heap, const char* source);

#endif /* SOLV_COMPILER_H */
