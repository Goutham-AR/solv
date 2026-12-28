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
    /* See tasks.h. NULL until a program uses std.tasks, and then nothing else here changes. */
    struct Tasks* tasks;
    bool          switching; /* the task that ran has stopped for now, and vm_run() returned */
    Value         returned;  /* what the function of a task gave back, when vm_run() has returned at its end */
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

/* ── For tasks.c ── */

/* Runs the code of the frames on the stack, until the first one returns or something stops it. */
Result vm_run(VM* vm);

/* Lets go of everything on the stack, after captured variables have got their own storage. */
void vm_clear_stack(VM* vm);

/* Where runtime errors go: stderr, but see tasks_error_file(). */
FILE* vm_error_file(VM* vm);

#endif /* SOLV_VM_H */
