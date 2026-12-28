#ifndef SOLV_VM_H
#define SOLV_VM_H

#include "common.h"
#include "object.h"
#include "heap.h"
#include "compiler.h"

#define FRAMES_MAX 1024
#define STACK_MAX  (16 * FRAMES_MAX)

/* One active function call. */
typedef struct {
    ObjClosure* closure;
    u8*         ip;
    Value*      slots; /* slot 0 is the closure itself, then arguments and locals */
} CallFrame;

typedef struct VM {
    CallFrame   frames[FRAMES_MAX];
    int         frame_count;
    Value       stack[STACK_MAX];
    Value*      stack_top;
    ObjUpvalue* open_upvalues; /* for variables still on the stack, topmost first */
    Heap        heap;
    Session     session;
    RootSource  roots;
} VM;

/*
 * In the REPL, what a program defines lives until vm_free(), for all later calls of
 * interpret(). Otherwise that is called only once. The VM can't be moved in between, because its heap points back at it.
 */
void   vm_init(VM* vm, bool is_repl);
void   vm_free(VM* vm);
Result interpret(VM* vm, const char* source);

/* For functions in C: prints a runtime error with the stack trace, and returns false. */
bool vm_error(VM* vm, const char* format, ...);

/*
 * Keeps a value on the stack, so that a garbage collection sees it, until vm_let_go()
 * takes the last `count` away. Returns false after an error if the stack is full.
 */
bool vm_keep(VM* vm, Value value);
void vm_let_go(VM* vm, int count);

/* Runs a script whose types nothing has checked. Any mistake in them is a runtime error. */
Result run_script(VM* vm, ObjFunction* script);

#endif /* SOLV_VM_H */
