#ifndef SOLV_COMPILER_H
#define SOLV_COMPILER_H

#include "common.h"
#include "scanner.h"
#include "object.h"

#define LOCALS_MAX   (UINT8_MAX + 1)
#define UPVALUES_MAX (UINT8_MAX + 1)

typedef struct {
    Token name;
    int   depth;
    int   slot;        /* position in the function's part of the stack */
    bool  initialized; /* false while its own initializer is being compiled */
    bool  captured;    /* whether a function inside this one uses it */
} Local;

/* Where a closure finds a variable it captures, at the time it is created. */
typedef struct {
    bool is_local; /* a local of the function directly around it, or one that captured itself */
    u8   index;    /* a stack slot or an upvalue index of that function */
} UpvalueSource;

/* State of one function being compiled. Nested functions link to the one around them. */
typedef struct Compiler {
    struct Compiler* enclosing;
    ObjFunction*     function;
    Local            locals[LOCALS_MAX];
    int              local_count;
    UpvalueSource    upvalues[UPVALUES_MAX]; /* function->upvalue_count of them */
    int              scope_depth;
    /*
     * How many values the function has on the stack at this point in the code.
     * A local can be declared in the middle of an expression, above values that
     * are still waiting, so its slot comes from here and not from local_count.
     */
    int              stack_height;
} Compiler;

/*
 * Returns the top-level script as a function owned by `heap`, or NULL on error.
 * Nothing marks it yet, so the caller has to before creating another object.
 */
ObjFunction* compile(Heap* heap, const char* source);

#endif /* SOLV_COMPILER_H */
