#ifndef SOLV_OBJECT_H
#define SOLV_OBJECT_H

#include "common.h"
#include "value.h"
#include "memory.h"
#include "table.h"
#include "bytecode.h"

typedef enum {
    OBJ_STRING,
    OBJ_FUNCTION,
    OBJ_NATIVE,
    OBJ_CLOSURE,
    OBJ_UPVALUE
} ObjType;

struct Obj {
    ObjType type;
    Obj*    next; /* next object owned by the same Heap */
};

/* Full definition of ObjString — forward-declared in table.h */
struct ObjString {
    struct Obj obj;
    int        length;
    char*      chars;
    u32        hash;
};

/* Compatible typedef redeclaration with the one in table.h (C11 §6.7.3) */
typedef struct ObjString ObjString;

typedef struct {
    struct Obj obj;
    int        arity;
    int        upvalue_count; /* how many variables of enclosing functions it captures */
    ObjString* name; /* NULL for the top-level script and for functions without a name */
    ByteCode   bytecode;
} ObjFunction;

/*
 * A variable captured by a closure. While the variable is on the stack, the
 * upvalue is open: `location` points at its slot, so the function that declared
 * it and every closure see the same value. When the variable goes out of scope,
 * its value moves into `closed` and `location` points there.
 */
typedef struct ObjUpvalue {
    struct Obj         obj;
    Value*             location;
    Value              closed;
    struct ObjUpvalue* next_open; /* next open upvalue, further down the stack */
} ObjUpvalue;

/* A function together with the variables it captured: what running code calls. */
typedef struct {
    struct Obj   obj;
    ObjFunction* function;
    int          upvalue_count;
    ObjUpvalue*  upvalues[];
} ObjClosure;

/* A function written in C. `args` holds exactly `arity` values. */
typedef Value (*NativeFn)(const Value* args);

typedef struct {
    struct Obj obj;
    int        arity;
    ObjString* name;
    NativeFn   function;
} ObjNative;

#define OBJ_TYPE(value)   (AS_OBJ(value)->type)
#define IS_STRING(value)  is_obj_type(value, OBJ_STRING)
#define AS_STRING(value)  ((ObjString*)AS_OBJ(value))
#define AS_CSTRING(value) (((ObjString*)AS_OBJ(value))->chars)

#define IS_FUNCTION(value) is_obj_type(value, OBJ_FUNCTION)
#define AS_FUNCTION(value) ((ObjFunction*)AS_OBJ(value))

#define IS_NATIVE(value) is_obj_type(value, OBJ_NATIVE)
#define AS_NATIVE(value) ((ObjNative*)AS_OBJ(value))

#define IS_CLOSURE(value) is_obj_type(value, OBJ_CLOSURE)
#define AS_CLOSURE(value) ((ObjClosure*)AS_OBJ(value))

static inline bool is_obj_type(Value value, ObjType type) {
    return IS_OBJ(value) && AS_OBJ(value)->type == type;
}

/* Owns every object created through it, until heap_free(). */
typedef struct {
    Obj*  objects;
    Table strings; /* interned strings, so equal strings are the same object */
} Heap;

void heap_init(Heap* heap);
void heap_free(Heap* heap);

void       obj_print(FILE* out, Value value);
u32        hash_string(const char* key, int length);
ObjString* copy_string(Heap* heap, const char* chars, int length);
ObjString* take_string(Heap* heap, char* chars, int length);

ObjFunction* new_function(Heap* heap);
ObjNative*   new_native(Heap* heap, ObjString* name, int arity, NativeFn function);
ObjClosure*  new_closure(Heap* heap, ObjFunction* function); /* its upvalues start as NULL */
ObjUpvalue*  new_upvalue(Heap* heap, Value* location);

#endif /* SOLV_OBJECT_H */
