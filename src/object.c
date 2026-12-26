#include "object.h"
#include "table.h"
#include "memory.h"
#include <stdio.h>
#include <string.h>

size_t closure_size(int upvalue_count) {
    return sizeof(ObjClosure) + sizeof(ObjUpvalue*) * (size_t)upvalue_count;
}

static ObjString* allocate_string(Heap* heap, char* chars, int length, u32 hash) {
    ObjString* string = (ObjString*)heap_allocate_object(heap, sizeof(ObjString), OBJ_STRING);
    string->length    = length;
    string->chars     = chars;
    string->hash      = hash;
    table_set(heap, &heap->strings, string, NIL_VAL);
    return string;
}

u32 hash_string(const char* key, int length) {
    u32 hash = 2166136261u;
    for (int i = 0; i < length; i++) {
        hash ^= (u8)key[i];
        hash *= 16777619u;
    }
    return hash;
}

ObjString* copy_string(Heap* heap, const char* chars, int length) {
    u32        hash     = hash_string(chars, length);
    ObjString* interned = table_find_string(&heap->strings, chars, length, hash);
    if (interned != NULL) return interned;

    char* copy = ALLOCATE(heap, char, length + 1);
    memcpy(copy, chars, (size_t)length);
    copy[length] = '\0';
    return allocate_string(heap, copy, length, hash);
}

ObjString* take_string(Heap* heap, char* chars, int length) {
    u32        hash     = hash_string(chars, length);
    ObjString* interned = table_find_string(&heap->strings, chars, length, hash);
    if (interned != NULL) {
        FREE_ARRAY(heap, char, chars, length + 1);
        return interned;
    }
    return allocate_string(heap, chars, length, hash);
}

ObjFunction* new_function(Heap* heap) {
    ObjFunction* function   = (ObjFunction*)heap_allocate_object(heap, sizeof(ObjFunction), OBJ_FUNCTION);
    function->arity         = 0;
    function->upvalue_count = 0;
    function->name          = NULL;
    bytecode_init(&function->bytecode);
    return function;
}

ObjNative* new_native(Heap* heap, ObjString* name, int arity, NativeFn function) {
    ObjNative* native = (ObjNative*)heap_allocate_object(heap, sizeof(ObjNative), OBJ_NATIVE);
    native->arity     = arity;
    native->name      = name;
    native->function  = function;
    return native;
}

ObjClosure* new_closure(Heap* heap, ObjFunction* function) {
    int         count   = function->upvalue_count;
    ObjClosure* closure = (ObjClosure*)heap_allocate_object(heap, closure_size(count), OBJ_CLOSURE);
    closure->function      = function;
    closure->upvalue_count = count;
    for (int i = 0; i < count; i++) closure->upvalues[i] = NULL;
    return closure;
}

ObjUpvalue* new_upvalue(Heap* heap, Value* location) {
    ObjUpvalue* upvalue = (ObjUpvalue*)heap_allocate_object(heap, sizeof(ObjUpvalue), OBJ_UPVALUE);
    upvalue->location   = location;
    upvalue->closed     = NIL_VAL;
    upvalue->next_open  = NULL;
    return upvalue;
}

static void print_function(FILE* out, const ObjFunction* function) {
    if (function->name != NULL) fprintf(out, "<fn %s>", function->name->chars);
    else                        fprintf(out, "<fn>");
}

void obj_print(FILE* out, Value value) {
    switch (OBJ_TYPE(value)) {
    case OBJ_STRING:
        fprintf(out, "%s", AS_CSTRING(value));
        break;
    case OBJ_FUNCTION:
        print_function(out, AS_FUNCTION(value));
        break;
    case OBJ_CLOSURE:
        print_function(out, AS_CLOSURE(value)->function);
        break;
    case OBJ_NATIVE:
        fprintf(out, "<fn %s>", AS_NATIVE(value)->name->chars);
        break;
    case OBJ_UPVALUE: /* never a value that a program can reach */
        fprintf(out, "<upvalue>");
        break;
    }
}
