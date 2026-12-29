#ifndef SOLV_AST_H
#define SOLV_AST_H

#include "common.h"
#include "memory.h"
#include "scanner.h"

/*
 * The syntax tree of a program: parse() makes it from the source, and generate()
 * makes bytecode from it. It refers to the source text and to no objects, so a
 * garbage collection doesn't need to know about it.
 *
 * The comments tell which members of Node.as each type uses.
 */
typedef enum {
    NODE_MISSING, /* where the parser found an error and not what had to be there */

    /* Expressions. If one starts with another, such as the callee of a call, that is `left`. */
    NODE_NUMBER,       /* number */
    NODE_STRING,       /* none: the text is that of the node, with quotes and escapes, see StringReader */
    NODE_LITERAL,      /* op: 'true', 'false' or 'nil' */
    NODE_GROUPING,     /* value: what is in the brackets */
    NODE_UNARY,        /* op, value */
    NODE_BINARY,       /* op, value: the right operand */
    NODE_AND,          /* parts: all operands of `a and b and c` */
    NODE_OR,           /* parts: the same for 'or' */
    NODE_VARIABLE,     /* name */
    NODE_ASSIGN,       /* name, value */
    NODE_CALL,         /* parts: the arguments */
    NODE_GET_FIELD,    /* name */
    NODE_SET_FIELD,    /* name, value */
    NODE_INVOKE,       /* name, parts: the arguments */
    NODE_GET_INDEX,    /* key */
    NODE_SET_INDEX,    /* key, value */
    NODE_LIST,         /* parts: the elements */
    NODE_MAP,          /* parts: MAP_ENTRY */
    NODE_MAP_ENTRY,    /* key, value */
    NODE_STRUCT_VALUE, /* at: the '{', parts: FIELD_VALUE */
    NODE_FIELD_VALUE,  /* name, value */
    NODE_IF,           /* parts: BRANCH, one more for each 'else if', value: the 'else' block or NULL */
    NODE_BRANCH,       /* arm, without a pattern */
    NODE_MATCH,        /* value: the subject, parts: ARM */
    NODE_ARM,          /* arm */
    NODE_FUNCTION,     /* function */
    NODE_BLOCK,        /* parts: the statements */

    /* Patterns, which all use `pattern` */
    NODE_ANY_PATTERN,     /* '_' */
    NODE_NAME_PATTERN,    /* name */
    NODE_VALUE_PATTERN,   /* low: a NUMBER, STRING or LITERAL */
    NODE_RANGE_PATTERN,   /* low, high: a NUMBER, or NULL for an open end, inclusive */
    NODE_VARIANT_PATTERN, /* module, before: the name of the enum, name: that of the variant, parts: patterns */
    NODE_EITHER_PATTERN,  /* parts: the patterns between the '|' */
    NODE_TYPE_PATTERN,    /* name, or '_', and type: a NAME_TYPE */

    /* Statements. At the top level, a definition also has is_pub. */
    NODE_EXPRESSION_STATEMENT, /* value, has_semicolon */
    NODE_RETURN,               /* value: NULL if there is none */
    NODE_BREAK,                /* none */
    NODE_CONTINUE,             /* none */
    NODE_WHILE,                /* loop: condition, body */
    NODE_FOR,                  /* loop: start, condition and step, which can be NULL, body */
    NODE_FOR_IN,               /* loop: name, in, list, body */
    NODE_DEF_VARIABLE,         /* name, annotation, value: NULL if there is none */
    NODE_DEF_FUNCTION,         /* name, value: a FUNCTION */
    NODE_DEF_METHOD,           /* method */
    NODE_STRUCT,               /* name, type_parameters, parts: FIELD. has_semicolon: made in C, see struct_declaration() */
    NODE_FIELD,                /* name, annotation, at: the '=', value: the default, or NULL if there is none */
    NODE_ENUM,                 /* name, type_parameters, parts: VARIANT */
    NODE_VARIANT,              /* name, parts: a NAME for each value it holds */
    NODE_NAME,                 /* name, annotation. A parameter, type parameter or part of a `use`, too. at: the '=' of a parameter that can be left out, see parameters() */
    NODE_USE,                  /* use */

    /* Types. A MISSING can be in place of any of them. Only the type checker uses them. */
    NODE_NAME_TYPE,     /* module, name, parts: the types in '<' and '>' */
    NODE_LIST_TYPE,     /* value: the type of the elements */
    NODE_MAP_TYPE,      /* key, value: the types of those */
    NODE_FUNCTION_TYPE, /* parts: the types of the parameters, value: that of the result, or NULL */
    NODE_OPTIONAL_TYPE, /* value: the type before the '?' */
} NodeType;

typedef struct Node Node;

/* In place of the number of a module: that of the main file, and of one that isn't found. */
#define NO_MODULE (-1)

typedef struct {
    Node* first;
    Node* last;
    int   count;
} NodeList;

/*
 * Where the VM finds a field or method without looking up its name. The checker finds
 * this out, so in a tree without checked types everything is BY_NAME.
 */
typedef struct {
    enum { BY_NAME, FIELD_AT, METHOD_AT } kind;
    u8 position; /* among the fields or the methods */
} Place;

struct Node {
    NodeType    type;
    /* Its place in the source: where it starts, and all of its text. */
    int         line;
    const char* start;
    int         length;
    Token       last; /* the token it ends with, whose line its last instructions get */
    Node*       next; /* in the NodeList that this is in */
    bool        is_pub; /* whether a definition has a 'pub' in front, so that other files can use it */
    /*
     * An expression such as `a + b + c` or `a.b().c` can be any number of nodes
     * deep to the left. `outer` is the way back up from `left`, so that visiting
     * them all takes a loop and no recursion.
     */
    Node*       left;
    Node*       outer;
    union {
        double number;
        struct {
            TokenType op;
            Token     name;
            Token     module;          /* the name of the module that `name` is in, before a '.', or no text */
            Token     at;
            Node*     key;
            Node*     value;
            NodeList  parts;
            Node*     annotation;      /* the type after the ':', or NULL if there is none */
            NodeList  type_parameters; /* a NAME for each */
            bool      has_semicolon;   /* whether a ';' ends it, which drops its value */
            bool      has_all_fields;  /* STRUCT_VALUE: whether no default is needed, which the checker finds */
            u8        nils;            /* CALL, INVOKE: how many parameters at the end are left out and get nil, which the checker finds */
            Place     place;           /* of what `name` is in a struct or enum */
        };
        struct {
            Node* pattern;
            Node* condition; /* NULL if there is none */
            Node* value;     /* an expression or a BLOCK */
        } arm;
        struct {
            Token    before; /* the last token before the pattern, or the first name in it */
            Token    pipe;   /* the '|' in front, unless it is the first in an EITHER_PATTERN */
            Token    module; /* the name of the module that the enum is in, or no text */
            Token    name;
            Node*    low;
            Node*    high;
            Node*    type;
            bool     inclusive;
            NodeList parts;
            struct Type* fits; /* of a variant or type: that of the values it can fit, which the checker finds */
        } pattern;
        struct {
            Token    name; /* for stack traces, empty for a function without a name */
            NodeList type_parameters; /* a NAME for each */
            NodeList parameters;
            Node*    result; /* its type, or NULL if there is none */
            Node*    needs;  /* the condition, or NULL if there is none */
            Node*    body;   /* a BLOCK, or the expression after '=' */
            bool     is_native; /* it is written in C, and the body is an empty BLOCK, see parse_library() */
        } function;
        struct {
            Token type; /* the name of the struct or enum */
            Token dot;
            Token name;
            Node* function;
            Place place;
        } method;
        struct {
            Token name;
            Token in;
            Token at; /* FOR: the ';' after the condition. FOR_IN: the last token before the body */
            Node* start;
            Node* condition;
            Node* step;
            Node* list;
            Node* body;
        } loop;
        struct {
            NodeList path;   /* a NAME for each part, as in `games.chess` */
            bool     has_as; /* whether it gets another name */
            Token    name;   /* what the file calls the module: the last part of the path, or the name after 'as' */
            NodeList names;  /* a NAME for each one between '{' and '}'. Then the file has only these, and not `name`. */
            int      module; /* the number of the module, or NO_MODULE as long as it isn't found */
        } use;
    } as;
};

/* Owns all nodes of a tree. */
typedef struct {
    Heap*             heap; /* only to count the memory */
    struct NodeBlock* blocks;
} NodeArena;

void  node_arena_init(NodeArena* arena, Heap* heap);
void  node_arena_free(NodeArena* arena);
Node* node_arena_add(NodeArena* arena, NodeType type); /* everything else in it is zero */

void node_list_add(NodeList* list, Node* node);

/* Whether a token is this word. */
bool token_is(const Token* token, const char* word);

/* Whether the name of a pattern is '_', which nothing can use. */
bool is_underscore(const Token* name);

/* Whether a match arm takes every value, so that no other arm can follow. */
bool arm_fits_all(const Node* arm);

/* Whether a statement defines the name in `as.name`: a variable, function, struct or enum. */
bool defines_name(const Node* node);

#endif /* SOLV_AST_H */
