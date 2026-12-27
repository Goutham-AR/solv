#ifndef SOLV_TYPES_H
#define SOLV_TYPES_H

#include "common.h"
#include "ast.h"
#include "pool.h"

/* The types that the checker works with. `solv check` makes them, running a program doesn't. */
typedef enum {
    TYPE_ERROR,   /* of an expression with a mistake: it fits everywhere, so that there is only one error */
    TYPE_NEVER,   /* of code that never gets to its end, such as a block with a return */
    TYPE_NOTHING, /* of a call that gives nothing back */
    TYPE_NUMBER,
    TYPE_STRING,
    TYPE_BOOL,
    TYPE_LIST,
    TYPE_MAP,
    TYPE_FUNCTION,
    TYPE_STRUCT,  /* of the values of a struct, each struct has its own */
    TYPE_ENUM,    /* the same for an enum */
    TYPE_NIL,     /* of nil itself, which is never a part of another type */
    TYPE_OPTIONAL, /* 'T?' */
    TYPE_UNKNOWN, /* of what an empty list or map holds, until something settles it */

    /* What a name can stand for besides a value */
    TYPE_STRUCT_ITSELF,
    TYPE_ENUM_ITSELF,
    TYPE_BUILT_IN,
} TypeKind;

typedef enum { BUILT_IN_PRINT, BUILT_IN_PUSH, BUILT_IN_LEN, BUILT_IN_HAS } BuiltIn;

typedef struct Type Type;

/* A variant of an enum. */
typedef struct {
    Token       name;
    const Node* node;
    Type*       type;   /* that of the enum's values */
    Type**      values; /* the types of what it holds */
    int         count;
} Variant;

struct Type {
    TypeKind kind;
    union {
        struct {
            Type* key; /* NULL for a list */
            Type* element;
        } collection;
        struct {
            Type**           parameters;
            int              count;
            Type*            result; /* TYPE_NOTHING if there is none, NULL as long as the checker looks for it */
            struct Function* about;  /* the function it was made for, or NULL. Only for error messages. */
        } function;
        struct {
            struct TypeInfo* info; /* the checker's */
            Token            name;
            Variant*         variants; /* of an enum */
            int              variant_count;
            int              level;    /* that of the scope that no value can leave, see leaves_block() */
        } declared; /* STRUCT, ENUM and those ITSELF */
        Type* not_nil; /* OPTIONAL: the T, which is the type of a value, but not NIL, OPTIONAL or UNKNOWN */
        struct {
            Type*       settled;
            const Node* node;   /* the empty list or map */
            int         level;  /* that of the outermost scope with something of this type */
            bool        is_key; /* only a string, number or bool can settle it */
            bool        quiet;  /* it met a mistake, so it is no error if nothing settles it */
            Type*       next;   /* in all_unknown */
        } unknown;
        BuiltIn built_in;
    } as;
};

typedef struct {
    Pool* pool;
    Type* first_unknown; /* all that were made, in that order */
    Type* last_unknown;
} TypeMaker;

Type* simple_type(TypeKind kind); /* one that has no other types in it */
Type* list_type(TypeMaker* maker, Type* element);
Type* map_type(TypeMaker* maker, Type* key, Type* value);
Type* function_type(TypeMaker* maker, int count); /* its members are still to be set */
Type* optional_type(TypeMaker* maker, Type* not_nil);
Type* unknown_type(TypeMaker* maker, const Node* node, int level);

/* The type itself, or what has settled it. Any type has to go through here before its kind counts. */
Type* settled(Type* type);

/* The same, but the T of a 'T?'. */
Type* without_nil(Type* type);

typedef enum {
    FITS,
    FITS_NOT,
    FITS_NOT_AS_KEY, /* it would have to be a string, number or bool */
    FITS_INSIDE_ITSELF, /* a list or map would have to hold itself */
    FITS_NOT_BY_NIL,    /* nil can't settle an unknown type, because it doesn't tell what else there can be */
    FITS_NOT_OUTSIDE,   /* see leaves_block() */
    FITS_TOO_DEEP,   /* there are too many types inside each other to tell */
} Fit;

/* Compares two types, which must be the same in every part. This settles unknown types in them. */
Fit fit(Type* a, Type* b);

/*
 * The same for a value of type `found` in a place of type `wanted`: a T and nil fit
 * a T?, too. With `or_nil`, a T? and nil also fit a T.
 */
Fit fit_value(Type* wanted, Type* found, bool or_nil);

/*
 * Each time a block runs, it makes a new enum, and no pattern fits a value of the one
 * from another time. So a type with an enum can't get out of the enum's block. Neither
 * can a struct from inside that block, whose fields and methods can use the enum.
 *
 * Returns the enum or struct that something of this type in a scope with this level
 * would take out of its block, or NULL. Unknown types in it are part of that scope from now on.
 */
Type* leaves_block(Type* type, int level);

/* Whether they are the same already. This settles nothing. */
bool same_type(Type* a, Type* b);

/* Makes the unknown types in it quiet. */
void quiet(Type* type);

/* Whether a part of it isn't known, so that a program can't have it as a written type. */
bool has_gaps(Type* type);

/* Whether it can be the key of a map. If it is unknown, it must become one from now on. */
bool fits_as_key(Type* type);

/* Whether it is that of a value, and not that of nothing, of a name or of an error. */
bool is_value_type(Type* type);

/* Adds it as a program would write it. With `lines`, the lines of structs are added. */
void write_type(Text* text, Type* type, bool lines);

/* The same in a sentence: "a number" or "a list of type [number]". */
void describe_type(Text* text, Type* type, bool lines);

#endif /* SOLV_TYPES_H */
