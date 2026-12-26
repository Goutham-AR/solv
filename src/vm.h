#ifndef SOLV_VM_H
#define SOLV_VM_H

#include "common.h"
#include "bytecode.h"
#include "object.h"
#include "table.h"

#define STACK_MAX 256

typedef struct {
    ByteCode* bytecode;
    u8*       ip;
    Value     stack[STACK_MAX];
    Value*    stack_top;
    Table     globals;
    Heap      heap;
} VM;

/* Globals live from vm_init() to vm_free(), across any number of interpret() calls. */
void   vm_init(VM* vm);
void   vm_free(VM* vm);
Result interpret(VM* vm, const char* source);

#endif /* SOLV_VM_H */
