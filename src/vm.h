#ifndef SOLV_VM_H
#define SOLV_VM_H

#include "common.h"
#include "object.h"
#include "table.h"
#include "heap.h"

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
    Table       globals;
    Heap        heap;
    RootSource  roots;
} VM;

/*
 * Globals live from vm_init() to vm_free(), across any number of interpret() calls.
 * The VM can't be moved in between, because its heap points back at it.
 */
void   vm_init(VM* vm);
void   vm_free(VM* vm);
Result interpret(VM* vm, const char* source);

#endif /* SOLV_VM_H */
