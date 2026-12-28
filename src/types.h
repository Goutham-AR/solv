#ifndef SOLV_TYPES_H
#define SOLV_TYPES_H

#include "common.h"
#include "ast.h"
#include "pool.h"

/* The types that the checker works with. They don't exist any longer when the program runs. */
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
    TYPE_ANY,      /* 'any', which every value fits */
    TYPE_PARAMETER, /* the T of a function, struct or enum, inside of that: it could be anything */
    TYPE_UNKNOWN, /* of what an empty list or map holds, or what a type parameter stands for, until something settles it */

    /* What a name can stand for besides a value */
    TYPE_STRUCT_ITSELF,
    TYPE_ENUM_ITSELF,
    TYPE_BUILT_IN,
    TYPE_MODULE_ITSELF,
} TypeKind;

typedef enum { BUILT_IN_PRINT, BUILT_IN_PUSH, BUILT_IN_LEN, BUILT_IN_HAS } BuiltIn;

typedef struct Type Type;

/* A file that others use, as messages show it. */
typedef struct {
    const char* name;  /* as in "games.chess" */
    const char* path;
    Token       shown; /* the name that it has in the file that is checked now. No text if there is none. */
    bool        is_current; /* it is that file itself */
    bool        in_library; /* it is a module of Solv, so the path is its name, as in std.math */
} ModuleName;

/* What messages have to add to the name of a struct or enum. */
typedef struct {
    const ModuleName* module; /* the file that it is from, or NULL for the main file and the REPL */
    bool              is_taken;    /* the file that is checked now has it without the name of the module */
    bool              is_private;  /* other files can't use it, and this wasn't reported yet */
    bool              is_replaced; /* a later line in the REPL has defined its name again */
} Naming;

/* A variant of an enum. */
typedef struct {
    Token       name;
    const Node* node;
    Type*       type;   /* that of the enum's values */
    Type**      values; /* the types of what it holds, see value_of_variant() */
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
            const Naming*    naming;
            Variant*         variants; /* of an enum */
            int              variant_count;
            int              level;    /* that of the scope that no value can leave, see leaves_block() */
            Type**           arguments; /* what its type parameters stand for: in its own code, for themselves */
            int              argument_count;
        } declared; /* STRUCT, ENUM and those ITSELF */
        Type* not_nil; /* OPTIONAL: the T, which is the type of a value, but not NIL. See settled(). */
        struct {
            Token               name;
            Token               owner;  /* the name of what has it */
            const struct Scope* scope;  /* the same for all type parameters of one function, struct or enum */
            int                 level;  /* that of this scope, which nothing of this type can leave */
            bool                of_function;
            bool                is_key; /* something has it as the keys of a map, so it stands for a string, number or bool */
            bool                was_key;      /* before this line in the REPL, see check_extended() */
            bool                is_used;      /* somewhere */
            bool                in_signature; /* in the parameters or the written result of its function */
        } parameter;
        struct {
            Type*       settled;
            Type*       parameter; /* the one that it stands for in one place, or NULL for an empty list or map */
            Type*       whole;  /* then: the type with that parameter, of a function, struct or enum. For messages. */
            const Node* node;   /* the empty list or map, or that place */
            int         level;  /* that of the outermost scope with something of this type */
            bool        is_key; /* only a string, number or bool can settle it */
            bool        quiet;  /* it met a mistake, so it is no error if nothing settles it */
            Type*       next;   /* in all_unknown */
        } unknown;
        BuiltIn built_in;
        struct CheckedModule* module; /* MODULE_ITSELF: the checker's */
    } as;
};

typedef struct {
    Pool* pool;
    Type* first_unknown; /* all that were made, in that order */
    Type* last_unknown;
    Type* culprit;       /* after FITS_NOT_OUTSIDE what can't leave its scope, after FITS_NOT_AS_KEY what can't be a key */
    bool  gave_up;       /* there were too many types inside each other for replace_parameters() */
} TypeMaker;

Type* simple_type(TypeKind kind); /* one that has no other types in it */
/*
 * The type `nil`, as a program writes it, as in Result<nil, string>. Unlike the type of
 * nil itself, which doesn't tell what else a place could hold, it can settle unknown types.
 */
Type* written_nil_type(void);
Type* list_type(TypeMaker* maker, Type* element);
Type* map_type(TypeMaker* maker, Type* key, Type* value);
Type* function_type(TypeMaker* maker, int count); /* its members are still to be set */
Type* optional_type(TypeMaker* maker, Type* not_nil);
Type* unknown_type(TypeMaker* maker, const Node* node, int level);

/* A struct or enum with other types for its type parameters. */
Type* with_arguments(TypeMaker* maker, const Type* declared, Type** arguments);

/* The type with each of the parameters replaced by the argument at the same position. */
Type* replace_parameters(TypeMaker* maker, Type* type, Type* const* parameters, Type* const* arguments, int count);

/* What a variant of the enum type `type` holds at a position. */
Type* value_of_variant(TypeMaker* maker, Type* type, const Variant* variant, int position);

/* The same type with `example` in place of everything that isn't known, to show how to write it. */
Type* example_of(TypeMaker* maker, Type* type, Type* example);

/*
 * The type itself, or what has settled it. Any type has to go through here before its
 * kind counts. A 'T?' is just the T if that can be nil already, which can also turn
 * out later, so a T that isn't known yet or a type parameter doesn't mean "not nil".
 */
Type* settled(Type* type);

/* The same, but the T of a 'T?'. */
bool  is_kind(Type* type, TypeKind kind);
/* Whether it is the type of nil itself, and not `nil` as a program writes it. */
bool  is_only_nil(Type* type);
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
Fit fit(TypeMaker* maker, Type* a, Type* b);

/*
 * The same for a value of type `found` in a place of type `wanted`: a T and nil fit
 * a T?, too, and everything fits any. With `or_nil`, a T? and nil also fit a T.
 */
Fit fit_value(TypeMaker* maker, Type* wanted, Type* found, bool or_nil);

/* Whether fit_value() could be FITS, as far as that can be told without settling anything. */
bool could_fit(Type* wanted, Type* found);

/*
 * Each time a block runs, it makes a new enum, and no pattern fits a value of the one
 * from another time. So a type with an enum can't get out of the enum's block. Neither
 * can a struct from inside that block, whose fields and methods can use the enum.
 *
 * The same goes for a type parameter, which can stand for another type each time.
 *
 * Returns the enum, struct or type parameter that something of this type in a scope with
 * this level would take out of its block, or NULL. Unknown types in it are part of that
 * scope from now on. Type parameters of the scope `own` are allowed, for
 * the result of a function, and those of `own_type`, for a method. If there are too many types to tell, it returns the type itself.
 */
Type* leaves_block(Type* type, int level, const struct Scope* own, const struct Scope* own_type);

/* Whether `part` is the type or inside it. */
bool has_part(Type* type, const Type* part);

/* Whether it has so many parts that comparing it would take too long. */
bool is_too_big(Type* type);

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

/* The first struct or enum in it that only the current file can use, or NULL. */
Type* private_part(Type* type);

/* Adds the name of a struct or enum as the current file has to write it. */
void write_declared_name(Text* text, const Type* type);

/* Adds it as a program would write it. With `lines`, the lines of structs are added. */
void write_type(Text* text, Type* type, bool lines);

/* The same in a sentence: "a number" or "a list of type [number]". */
void describe_type(Text* text, Type* type, bool lines);

#endif /* SOLV_TYPES_H */
