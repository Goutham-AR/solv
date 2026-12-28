#ifndef SOLV_VALUE_H
#define SOLV_VALUE_H

#include "common.h"
#include "memory.h"

/* Forward declaration — breaks circular dependency with object.h */
struct Obj;
typedef struct Obj Obj;

typedef enum {
    OBJ_STRING,
    OBJ_FUNCTION,
    OBJ_NATIVE,
    OBJ_CLOSURE,
    OBJ_UPVALUE,
    OBJ_GLOBAL,
    OBJ_LIST,
    OBJ_MAP,
    OBJ_STRUCT,
    OBJ_INSTANCE,
    OBJ_ENUM,
    OBJ_VARIANT,
    OBJ_TASK,    /* see tasks.h */
    OBJ_CHANNEL
} ObjType;

typedef enum {
    VAL_BOOL,
    VAL_NIL,
    VAL_NUMBER,
    VAL_OBJ,
    VAL_UNSET /* a struct's field that has no value yet, which no program can see */
} ValueType;

typedef struct {
    ValueType type;
    union {
        bool   as_bool;
        double as_number;
        Obj*   as_obj;
    } as;
} Value;

/* Value constructors */
#define BOOL_VAL(v)   ((Value){ VAL_BOOL,   { .as_bool   = (v)         } })
#define NIL_VAL       ((Value){ VAL_NIL,    { .as_number = 0.0         } })
#define NUMBER_VAL(v) ((Value){ VAL_NUMBER, { .as_number = (v)         } })
#define UNSET_VAL     ((Value){ VAL_UNSET,  { .as_number = 0.0         } })
#define OBJ_VAL(obj)  ((Value){ VAL_OBJ,   { .as_obj    = (Obj*)(obj)  } })

/* Value accessors */
#define AS_BOOL(v)    ((v).as.as_bool)
#define AS_NUMBER(v)  ((v).as.as_number)
#define AS_OBJ(v)     ((v).as.as_obj)

/* Type checks */
#define IS_BOOL(v)    ((v).type == VAL_BOOL)
#define IS_NIL(v)     ((v).type == VAL_NIL)
#define IS_NUMBER(v)  ((v).type == VAL_NUMBER)
#define IS_OBJ(v)     ((v).type == VAL_OBJ)
#define IS_UNSET(v)   ((v).type == VAL_UNSET)

/* Dynamic array of Values (replaces std::vector<Value>) */
typedef struct {
    int    capacity;
    int    count;
    Value* values;
} ValueArray;

void value_array_init(ValueArray* array);
int  value_array_write(Heap* heap, ValueArray* array, Value value);
void value_array_free(Heap* heap, ValueArray* array);

void value_print(FILE* out, Value value);
/* Puts strings in quotes, which tells "9" from the number 9. */
void value_print_quoted(FILE* out, Value value);
/* Lists, maps, structs and enums are only equal to themselves here, see equal.h. */
bool values_equal(Value a, Value b);

#endif /* SOLV_VALUE_H */
