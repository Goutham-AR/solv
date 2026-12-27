#ifndef SOLV_INSTRUCTIONS_H
#define SOLV_INSTRUCTIONS_H

#include "common.h"

typedef enum {
    OP_RETURN,
    OP_CONSTANT,
    OP_NEGATE,
    OP_ADD,
    OP_SUBTRACT,
    OP_MULTIPLY,
    OP_DIVIDE,
    OP_NIL,
    OP_TRUE,
    OP_FALSE,
    OP_NOT,
    OP_EQUAL,
    OP_GREATER,
    OP_LESS,
    OP_POP,
    OP_DUP,      /* push a copy of the top value */
    OP_SLIDE,    /* n: drop the n values below the top one */
    OP_DEFINE_GLOBAL,
    OP_GET_GLOBAL,
    OP_SET_GLOBAL,
    OP_SET_LOCAL,
    OP_GET_LOCAL,
    OP_GET_UPVALUE,
    OP_SET_UPVALUE,
    OP_CLOSE_UPVALUES, /* slot: captured variables from this slot up get their own storage */
    OP_CLOSURE,  /* function, then an UpvalueSource per captured variable: push a closure */
    OP_LIST,      /* push an empty list */
    OP_LIST_ADD,  /* [list, value] -> [list] */
    OP_MAP,       /* push an empty map */
    OP_MAP_ADD,   /* [map, key, value] -> [map] */
    OP_GET_INDEX, /* [list or map, index or key] -> [value] */
    OP_SET_INDEX, /* [list or map, index or key, value] -> [value] */
    OP_FOR_NEXT,  /* offset: [list or map, position] -> [same, position + 1, element], or jump at the end */
    OP_STRUCT,     /* name: [closure that sets defaults] -> [struct] */
    OP_FIELD,      /* name, whether it has a default: add a field to the struct on top */
    OP_METHOD,     /* name: [struct or enum, closure] -> [] */
    OP_ENUM,       /* name: push an enum without variants */
    OP_VARIANT,    /* name, value count: add a variant to the enum on top */
    OP_NEW,        /* [struct] -> [struct, value of it without fields] */
    OP_INIT_FIELD, /* name: [new value, field] -> [new value] */
    OP_DEFAULT,    /* name, offset: jump if the new value on top has that field already */
    OP_NEW_DONE,   /* [struct, new value] -> [value], after setting defaults */
    OP_GET_FIELD,  /* name: [value] -> [field], or a function of a struct or enum, or a variant */
    OP_SET_FIELD,  /* name: [value, field] -> [field] */
    OP_INVOKE,     /* name, argument count: like OP_GET_FIELD and OP_CALL, but passes `self` or creates a variant */
    OP_JMP_IF_FALSE,
    OP_JMP,
    OP_LOOP,
    OP_CALL,
    OP_IN_RANGE, /* inclusive: [value, low, high] -> [value, bool], nil is an open end */
    OP_IS_VARIANT, /* name, value count of the pattern: [value, enum] -> [value, bool] */
    OP_VARIANT_VALUE, /* distance, position: push what the variant that far below the top holds there */
    OP_NO_MATCH, /* stop with an error about the value on top */
    OP_NEEDS,    /* text: pop a condition, and stop with an error if it is false */
    OP_IS_SIMPLE, /* simple type: [value] -> [value, bool] */
    OP_IS_OF_TYPE /* [value, struct or enum] -> [value, bool] */
} OpCode;

/* The types without a value of their own, which OP_IS_SIMPLE looks for. */
typedef enum { SIMPLE_NUMBER, SIMPLE_STRING, SIMPLE_BOOL } SimpleType;

static inline u8     to_u8(OpCode code) { return (u8)code;    }
static inline OpCode to_op(u8 byte)     { return (OpCode)byte; }

#endif /* SOLV_INSTRUCTIONS_H */
