#ifndef SOLV_OBJECT_H
#define SOLV_OBJECT_H

#include "common.h"
#include "value.h"
#include "memory.h"
#include "table.h"
#include "bytecode.h"
#include "heap.h"
#include "map.h"

struct Obj {
    ObjType type;
    bool    marked; /* found to be in use by the garbage collection that is running */
    Obj*    next;   /* next object owned by the same Heap */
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
    bool       has_self;      /* whether the first parameter is `self` */
    int        upvalue_count; /* how many variables of enclosing functions it captures */
    ObjString* name; /* NULL for the top-level script and for functions without a name */
    ObjString* path; /* of the file it is in, or NULL for the main file and the REPL */
    bool       in_library; /* whether it is part of the standard library, which stack traces leave out */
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

/* A variable of the top level. The code that uses it has this as a constant. */
typedef struct {
    struct Obj obj;
    ObjString* name;
    Value      value;
    bool       is_defined; /* whether its definition has run */
} ObjGlobal;

/* A function together with the variables it captured: what running code calls. */
typedef struct {
    struct Obj   obj;
    ObjFunction* function;
    int          upvalue_count;
    ObjUpvalue*  upvalues[];
} ObjClosure;

struct VM;

/*
 * A function written in C. `args` holds exactly `arity` values, which stay on
 * the stack during the call. Returns false after reporting a runtime error.
 */
typedef bool (*NativeFn)(struct VM* vm, const Value* args, Value* result);

typedef struct {
    struct Obj obj;
    int        arity;
    ObjString* name;
    NativeFn   function;
} ObjNative;

typedef struct {
    struct Obj obj;
    ValueArray items;
    bool       printing; /* so that printing a list that contains itself ends */
} ObjList;

typedef struct {
    struct Obj obj;
    Map        map;
    bool       printing;
} ObjMap;

typedef struct {
    ObjString* name;
    bool       has_default;
} StructField;

/* What `struct Name { ... }` creates. */
typedef struct {
    struct Obj   obj;
    ObjString*   name;
    int          field_count;
    int          field_capacity;
    StructField* fields;
    Table        members;  /* names to the position of a field, or to the closure of a method */
    ValueArray   methods;  /* the closures by the position that the checker gave them, UNSET if not defined yet */
    ObjClosure*  defaults; /* takes a new value and sets the fields that have none yet */
} ObjStruct;

/* A value of a struct. */
typedef struct {
    struct Obj obj;
    ObjStruct* type;
    bool       printing;
    int        field_count;
    Value      fields[];
} ObjInstance;

/* One of the forms that a value of an enum can have. */
typedef struct {
    ObjString* name;
    int        value_count;
} EnumVariant;

/* What `enum Name { ... }` creates. */
typedef struct {
    struct Obj   obj;
    ObjString*   name;
    int          variant_count;
    int          variant_capacity;
    EnumVariant* variants;
    Table        members; /* names to the position of a variant, or to the closure of a method */
    ValueArray   methods; /* as in ObjStruct */
} ObjEnum;

/* A value of an enum: which variant it is, and what that holds. */
typedef struct {
    struct Obj obj;
    ObjEnum*   type;
    int        index; /* in type->variants */
    bool       printing;
    int        count;
    Value      values[];
} ObjVariant;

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

#define AS_GLOBAL(value) ((ObjGlobal*)AS_OBJ(value))

#define IS_LIST(value) is_obj_type(value, OBJ_LIST)
#define AS_LIST(value) ((ObjList*)AS_OBJ(value))

#define IS_MAP(value) is_obj_type(value, OBJ_MAP)
#define AS_MAP(value) ((ObjMap*)AS_OBJ(value))

#define IS_STRUCT(value) is_obj_type(value, OBJ_STRUCT)
#define AS_STRUCT(value) ((ObjStruct*)AS_OBJ(value))

#define IS_INSTANCE(value) is_obj_type(value, OBJ_INSTANCE)
#define AS_INSTANCE(value) ((ObjInstance*)AS_OBJ(value))

#define IS_ENUM(value) is_obj_type(value, OBJ_ENUM)
#define AS_ENUM(value) ((ObjEnum*)AS_OBJ(value))

#define IS_VARIANT(value) is_obj_type(value, OBJ_VARIANT)
#define AS_VARIANT(value) ((ObjVariant*)AS_OBJ(value))

static inline bool is_obj_type(Value value, ObjType type) {
    return IS_OBJ(value) && AS_OBJ(value)->type == type;
}

void       obj_print(FILE* out, Value value);
u32        hash_string(const char* key, int length);
ObjString* copy_string(Heap* heap, const char* chars, int length);
ObjString* take_string(Heap* heap, char* chars, int length);

ObjFunction* new_function(Heap* heap);
ObjNative*   new_native(Heap* heap, ObjString* name, int arity, NativeFn function);
size_t       closure_size(int upvalue_count);
ObjClosure*  new_closure(Heap* heap, ObjFunction* function); /* its upvalues start as NULL */
ObjUpvalue*  new_upvalue(Heap* heap, Value* location);
ObjGlobal*   new_global(Heap* heap, ObjString* name);
ObjList*     new_list(Heap* heap);
ObjMap*      new_map(Heap* heap);
ObjStruct*   new_struct(Heap* heap, ObjString* name, ObjClosure* defaults);
void         struct_add_field(Heap* heap, ObjStruct* type, ObjString* name, bool has_default);
size_t       instance_size(int field_count);
ObjInstance* new_instance(Heap* heap, ObjStruct* type); /* its fields are unset */
ObjEnum*     new_enum(Heap* heap, ObjString* name);
void         enum_add_variant(Heap* heap, ObjEnum* type, ObjString* name, int value_count);
size_t       variant_size(int value_count);
ObjVariant*  new_variant(Heap* heap, ObjEnum* type, int index, const Value* values);

#endif /* SOLV_OBJECT_H */
