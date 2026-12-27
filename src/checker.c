#include "checker.h"
#include "heap.h"
#include "type_errors.h"
#include "types.h"
#include <stdarg.h>
#include <string.h>

/*
 * The checker goes through the tree once, in the order of the source. Where the type
 * that a value must have is known, it goes down the tree as a Want. Otherwise the
 * type comes up from the parts of an expression.
 *
 * Top-level names can be used before their line. If the type of one isn't written,
 * the checker jumps ahead to work it out, and doesn't go there again later.
 *
 * Names must mean the same here as in codegen.c, or a program could be called
 * correct for another variable than the one it uses.
 */

/* How deep in the tree the checker can be to still jump somewhere else, see NESTING_MAX in parser.c. */
#define JUMP_DEPTH_MAX 500

typedef struct Scope      Scope;
typedef struct StructInfo StructInfo;

/* How far the checker is with something whose type it may have to work out. */
typedef enum { NOT_STARTED, STARTED, DONE } Progress;

/*
 * Code that runs when something is called: that of a function, or the defaults of a
 * struct. This tells what it can call, to find methods that are called too early.
 */
typedef struct Code {
    const char*      start;
    struct CodeLink* calls;
    bool             calls_any;     /* whether it calls a value, which can be any function in Checker.values */
    bool             is_replaced;   /* its variable gets other functions, too */
    bool             is_value;      /* whether it is in Checker.values */
    bool             is_reached;
    struct Function* global_method; /* the one with this code, or NULL */
    struct Code*     next_value;
    struct Code*     next_in_search;
} Code;

typedef struct CodeLink {
    Code*            code;
    struct CodeLink* next;
} CodeLink;

/* A call in top-level code. */
typedef struct {
    Code*       code; /* NULL for any in Checker.values */
    const Node* node;
    const char* end;  /* of the top-level statement that it is in */
} TopLevelCall;

/* A function, with or without a name, or a method. */
typedef struct Function {
    const Node*      node;        /* the FUNCTION */
    const Node*      declaration; /* the DEF_METHOD, or NULL if it isn't a method */
    Token            name;        /* for a method without that of the struct; no text if there is none */
    bool             has_self;    /* whether it is called on a value */
    Type*            type;
    Scope*           scope;       /* of its parameters, but at first with only its type parameters */
    Progress         progress;
    Type*            last_value;  /* what its last line gives, or NULL, if no written type says so */
    bool             returns_value; /* although it has no '->', which has been reported */
    bool             must_give_nothing; /* because of where it is used */
    Code             code;
    struct Function* next;        /* in Scope.methods */
    struct Function* next_method; /* in StructInfo.methods */
} Function;

typedef struct {
    Token       name;
    const Node* node;
    Type*       type; /* NULL as long as the default isn't checked and no type is written */
    Progress    progress; /* of its default */
} Field;

struct StructInfo {
    Token       name;
    const Node* node;
    Type*       type;   /* of its values */
    Type*       itself;
    Scope*      scope;  /* has only its type parameters */
    Field*      fields;
    int         field_count;
    Function*   methods;
    const Node* last_effect;       /* that of its scope when the struct was declared */
    Code        defaults;
    bool        defaults_checked;
};

/* A name that can stand in an expression. */
typedef struct Variable {
    Token            name;
    const Node*      node;      /* its declaration, at the top level */
    Type*            type;      /* NULL if it is a top-level one that wasn't reached yet and has no written type */
    Function*        function;  /* or NULL. Its result may still have to be worked out. */
    Progress         progress;
    bool             ambiguous; /* defined more than once */
    struct Variable* next;
} Variable;

/* A name that can stand in a type. */
typedef struct TypeName {
    Token            name;
    const Node*      node;
    Type*            type; /* an error for everything that can't be checked yet */
    StructInfo*      info; /* NULL if it isn't a struct */
    Scope*           scope; /* has only its type parameters */
    int              parameter_count;
    struct TypeName* next;
} TypeName;

/* The function whose code is being checked, or the default of a field. NULL for top-level code. */
typedef struct {
    Function* function; /* NULL for a default */
    bool      finds_result; /* because it has '=' and no written result */
    Type*     result;    /* then: what the first `return` gives, or NULL */
    Code*     code;
} Context;

struct Scope {
    Scope*      outer;
    Context*    context;
    const Node* block;     /* whose statements are in it, or NULL */
    Variable*   variables; /* the last one first */
    TypeName*   type_names;
    Function*   methods;   /* those declared in it, of any struct */
    const Node* last_effect; /* the last code directly in it that can take a value out of it, or NULL */
};

typedef struct {
    Heap*         heap;
    Pool          pool;
    TypeMaker     types;
    TypeErrorList errors;
    Scope         built_ins;
    Scope         globals;
    Scope*        scope;
    Context*      context;
    const Node*   statement; /* the top-level one */
    int           depth;     /* how many expressions are around this one */
    bool          skipped;   /* whether there was something it can't check yet */
    Function*     called;    /* by the last call that gave nothing back, NULL if it isn't known */
    const Token*  called_name; /* or NULL */
    Code*         values;    /* the functions that are used as values */
    TopLevelCall* calls;
    int           call_count;
    int           call_capacity;
} Checker;

/* ── What a place in the program needs ── */

typedef enum {
    DROPPED, /* the value isn't used, so there need not be one */
    EITHER,  /* a value or nothing, but on each way through the code the same */
    NEEDED,
} Use;

typedef enum {
    MUST_BE, /* "`what` must be a number, but this is a string" */
    RULE,    /* "`what`, but this is a string" */
    COMPARE, /* "`what`. The left side is a number, but this is a string" */
} Wording;

typedef struct {
    Use          use;
    Type*        type;    /* NULL if any will do */
    Wording      wording;
    const char*  what;    /* for messages, a format for `name` and `position` */
    const Token* name;
    int          position;
    const char*  like;    /* goes after the type, or NULL */
} Want;

static const Want DROP       = {.use = DROPPED};
static const Want ANY_RESULT = {.use = EITHER};
static const Want ANY_VALUE  = {.use = NEEDED};

/* For a value that goes with a mistake that was already reported, so that its own type can't be wrong. */
static Want anything(void) { return (Want){.use = NEEDED, .type = simple_type(TYPE_ERROR)}; }

/* ── Messages ── */

/*
 * %s: a string, %d: a number, %N: the text of a Token*, %Y: a type as written,
 * %T: a type in a sentence, %A: a number of arguments.
 */
static void add_format(Text* text, const char* format, va_list args) {
    for (const char* c = format; *c != '\0'; c++) {
        if (*c != '%') {
            text_add(text, c, 1);
            continue;
        }
        switch (*++c) {
        case 's': text_add_string(text, va_arg(args, const char*)); break;
        case 'd': text_add_number(text, va_arg(args, int)); break;
        case 'N': {
            const Token* token = va_arg(args, const Token*);
            text_add(text, token->start, token->length);
            break;
        }
        case 'Y': write_type(text, va_arg(args, Type*), false); break;
        case 'T': {
            Type* type = va_arg(args, Type*);
            describe_type(text, type, false);
            quiet(type); /* that nothing settles it can be because of this mistake */
            break;
        }
        case 'A': {
            int count = va_arg(args, int);
            if (count == 0) text_add_string(text, "no");
            else            text_add_number(text, count);
            text_add_string(text, count == 1 ? " argument" : " arguments");
            break;
        }
        }
    }
}

static void add_text(Text* text, const char* format, ...) {
    va_list args;
    va_start(args, format);
    add_format(text, format, args);
    va_end(args);
}

static TypeError* report_text(Checker* c, const char* start, int length, const Text* text) {
    type_error_list_add(c->heap, &c->errors, (TypeError){.start = start, .length = length, .message = text->chars});
    return &c->errors.items[c->errors.count - 1];
}

/* Reports a mistake in the code of a node. The result is valid until the next one. */
static TypeError* report(Checker* c, const Node* node, const char* format, ...) {
    Text    text = {.pool = &c->pool};
    va_list args;
    va_start(args, format);
    add_format(&text, format, args);
    va_end(args);
    return report_text(c, node->start, node->length, &text);
}

static TypeError* report_token(Checker* c, const Token* token, const char* format, ...) {
    Text    text = {.pool = &c->pool};
    va_list args;
    va_start(args, format);
    add_format(&text, format, args);
    va_end(args);
    return report_text(c, token->start, token->length, &text);
}

/* Reports a part of the program that this checker doesn't cover. */
static Type* cannot_check(Checker* c, const Node* node, int length, const char* what) {
    Text text = {.pool = &c->pool};
    add_text(&text, "The checker can't check %s yet", what);
    report_text(c, node->start, length, &text);
    c->skipped = true;
    return simple_type(TYPE_ERROR);
}

/* Something whose type is needed now, but only depends on an empty list or map. */
static Type* report_unknown(Checker* c, const Node* node, Type* type) {
    const Node* empty   = type->as.unknown.node;
    bool        is_list = empty->type == NODE_LIST;
    report(c, node, "The type of this isn't known yet, because nothing before it tells what the empty %s on line %d holds. "
                    "Write its type, as in %s",
           is_list ? "list" : "map", empty->line,
           is_list ? "def names: [string] = []" : "def ages: {string: number} = {}");
    quiet(type);
    return simple_type(TYPE_ERROR);
}

static void add_what(Text* text, const Want* want) {
    for (const char* c = want->what; *c != '\0'; c++) {
        if (*c != '%') {
            text_add(text, c, 1);
        } else if (*++c == 'N') {
            text_add(text, want->name->start, want->name->length);
        } else {
            text_add_number(text, want->position);
        }
    }
}

/* Reports a value that isn't of the type it must have. */
static void report_mismatch(Checker* c, const Node* node, Type* found, const Want* want) {
    Text expected = {.pool = &c->pool};
    Text actual   = {.pool = &c->pool};
    describe_type(&expected, want->type, false);
    describe_type(&actual, found, false);
    if (strcmp(expected.chars, actual.chars) == 0) { /* two structs with the same name */
        expected.length = actual.length = 0;
        describe_type(&expected, want->type, true);
        describe_type(&actual, found, true);
    }
    Text text = {.pool = &c->pool};
    add_what(&text, want);
    if (want->wording == MUST_BE) add_text(&text, " must be %s%s", expected.chars, want->like != NULL ? want->like : "");
    if (want->wording == COMPARE) add_text(&text, ". The left side is %s", expected.chars);
    add_text(&text, ", but this is %s", actual.chars);
    report_text(c, node->start, node->length, &text);
    quiet(want->type);
    quiet(found);
}

static void report_nothing(Checker* c, const Node* node) {
    TypeError* error = c->called_name != NULL
        ? report(c, node, "%N gives nothing back, so it can't be used as a value", c->called_name)
        : report(c, node, "This function gives nothing back, so this can't be used as a value");
    error->about = c->called;
}

/* Checks what an expression gives against what its place needs. Returns an error type after reporting one. */
static Type* finish(Checker* c, const Node* node, Type* type, const Want* want) {
    type = settled(type);
    if (want->use == DROPPED) return type;
    switch (type->kind) {
    case TYPE_STRUCT_ITSELF: {
        const Token* name = &type->as.structure.name;
        report(c, node, "%N is the struct itself and not a value. It can only create one, as in %N { ... }, "
                        "or call a function, as in %N.name()", name, name, name);
        return simple_type(TYPE_ERROR);
    }
    case TYPE_BUILT_IN:
        report(c, node, "%N is built in and can only be called. Put it in a function to use it as a value", &node->as.name);
        return simple_type(TYPE_ERROR);
    case TYPE_NOTHING:
        if (want->use == EITHER) return type;
        report_nothing(c, node);
        return simple_type(TYPE_ERROR);
    case TYPE_NEVER:
        return type;
    default:
        break;
    }
    if (want->type == NULL) return type;

    switch (fit(want->type, type)) {
    case FITS:
        return type;
    case FITS_NOT:
        report_mismatch(c, node, type, want);
        break;
    case FITS_NOT_AS_KEY:
        report(c, node, "A map key must be a string, a number or a bool, but this is %T", type);
        quiet(want->type);
        break;
    case FITS_INSIDE_ITSELF:
        report(c, node, "This would put a list or map into itself, and no type can describe that");
        quiet(type);
        break;
    case FITS_TOO_DEEP:
        report(c, node, "There are too many types inside each other to check this");
        break;
    }
    return simple_type(TYPE_ERROR);
}

static bool is_kind(Type* type, TypeKind kind) { return settled(type)->kind == kind; }

/* Whether nothing more can be said about the type, because of a mistake or because no value gets here. */
static bool is_lost(Type* type) { return is_kind(type, TYPE_ERROR) || is_kind(type, TYPE_NEVER); }

/* The type for something that keeps a value of type `type`. */
static Type* kept(Type* type) { return is_lost(type) ? simple_type(TYPE_ERROR) : type; }

/* ── Scopes ── */

static Scope* new_scope(Checker* c, Scope* outer) {
    Scope* scope   = POOL_NEW(&c->pool, Scope);
    scope->outer   = outer;
    scope->context = c->context;
    return scope;
}

static Variable* add_variable(Checker* c, Scope* scope, const Token* name, Type* type) {
    Variable* variable = POOL_NEW(&c->pool, Variable);
    variable->name     = *name;
    variable->type     = type;
    variable->next     = scope->variables;
    scope->variables   = variable;
    return variable;
}

static Variable* find_in_scope(const Scope* scope, const Token* name) {
    for (Variable* variable = scope->variables; variable != NULL; variable = variable->next) {
        if (identifiers_equal(&variable->name, name)) return variable;
    }
    return NULL;
}

static Variable* find_variable(const Checker* c, const Token* name) {
    for (const Scope* scope = c->scope; scope != NULL; scope = scope->outer) {
        Variable* variable = find_in_scope(scope, name);
        if (variable != NULL) return variable;
    }
    return NULL;
}

static TypeName* find_type_name_in(const Scope* scope, const Token* name) {
    for (TypeName* type_name = scope->type_names; type_name != NULL; type_name = type_name->next) {
        if (identifiers_equal(&type_name->name, name)) return type_name;
    }
    return NULL;
}

static TypeName* find_type_name(const Checker* c, const Token* name) {
    for (const Scope* scope = c->scope; scope != NULL; scope = scope->outer) {
        TypeName* type_name = find_type_name_in(scope, name);
        if (type_name != NULL) return type_name;
    }
    return NULL;
}

/* Finds what a block around this point defines under a name, although only further down. */
static const Node* find_further_down(const Checker* c, const Token* name) {
    for (const Scope* scope = c->scope; scope != &c->globals && scope != NULL; scope = scope->outer) {
        if (scope->block == NULL) continue;
        for (const Node* node = scope->block->as.parts.first; node != NULL; node = node->next) {
            bool defines = node->type == NODE_DEF_VARIABLE || node->type == NODE_DEF_FUNCTION ||
                           node->type == NODE_STRUCT || node->type == NODE_ENUM;
            if (defines && node->start > name->start && identifiers_equal(&node->as.name, name)) return node;
        }
    }
    return NULL;
}

/* Tells that `node` can take a value out of the blocks around it. */
static void has_effect(Checker* c, const Node* node) {
    for (Scope* scope = c->scope; scope != NULL && scope->context == c->context; scope = scope->outer)
        scope->last_effect = node;
}

/* Tells that `node` calls a function or creates a struct with its defaults. `code` is NULL if it isn't known. */
static void calls_code(Checker* c, const Node* node, Code* code) {
    has_effect(c, node);
    if (c->context != NULL) {
        Code* caller = c->context->code;
        if (code == NULL) {
            caller->calls_any = true;
        } else {
            CodeLink* link = POOL_NEW(&c->pool, CodeLink);
            link->code     = code;
            link->next     = caller->calls;
            caller->calls  = link;
        }
        return;
    }
    if (c->call_count == c->call_capacity) {
        int old          = c->call_capacity;
        c->call_capacity = GROW_CAPACITY(old);
        c->calls         = GROW_ARRAY(c->heap, TopLevelCall, c->calls, old, c->call_capacity);
    }
    const Token* last = &c->statement->last;
    c->calls[c->call_count++] = (TopLevelCall){.code = code, .node = node, .end = last->start + last->length};
}

/* Tells that a function is used as a value, so that calls of values can call it. */
static void becomes_value(Checker* c, Code* code) {
    if (code->is_value) return;
    code->is_value   = true;
    code->next_value = c->values;
    c->values        = code;
}

/* ── Written types ── */

static Type* written_type(Checker* c, const Node* node);

static bool is_name(const Token* token, const char* name) {
    return token->length == (int)strlen(name) && memcmp(token->start, name, (size_t)token->length) == 0;
}

/* Returns the type that is always there under a name, or NULL if there is none. */
static Type* built_in_type(const Token* name) {
    if (is_name(name, "number")) return simple_type(TYPE_NUMBER);
    if (is_name(name, "string")) return simple_type(TYPE_STRING);
    if (is_name(name, "bool"))   return simple_type(TYPE_BOOL);
    if (is_name(name, "any"))    return simple_type(TYPE_ERROR);
    return NULL;
}

static Type* named_type(Checker* c, const Node* node) {
    const Token* name = &node->as.name;
    for (const Node* part = node->as.parts.first; part != NULL; part = part->next) written_type(c, part);

    Type* built_in = built_in_type(name);
    if (built_in != NULL && built_in->kind == TYPE_ERROR) return cannot_check(c, node, name->length, "'any'");
    const TypeName* type_name = built_in == NULL ? find_type_name(c, name) : NULL;
    if (built_in == NULL && type_name == NULL) {
        report_token(c, name, "There is no type called %N", name);
        return simple_type(TYPE_ERROR);
    }
    if (node->as.parts.count > 0 && (built_in != NULL || type_name->parameter_count == 0)) {
        report(c, node, "%N has no type parameters, so no '<' can follow", name);
        return simple_type(TYPE_ERROR);
    }
    return built_in != NULL ? built_in : type_name->type;
}

static Type* written_type(Checker* c, const Node* node) {
    switch (node->type) {
    case NODE_NAME_TYPE:
        return named_type(c, node);
    case NODE_LIST_TYPE:
        return list_type(&c->types, written_type(c, node->as.value));
    case NODE_MAP_TYPE: {
        Type* key = written_type(c, node->as.key);
        if (!fits_as_key(key)) {
            report(c, node->as.key, "A map key must be a string, a number or a bool, and not %T", key);
            key = simple_type(TYPE_ERROR);
        }
        return map_type(&c->types, key, written_type(c, node->as.value));
    }
    case NODE_FUNCTION_TYPE: {
        Type* type = function_type(&c->types, node->as.parts.count);
        int   i    = 0;
        for (const Node* part = node->as.parts.first; part != NULL; part = part->next)
            type->as.function.parameters[i++] = written_type(c, part);
        type->as.function.result = node->as.value != NULL ? written_type(c, node->as.value) : simple_type(TYPE_NOTHING);
        return type;
    }
    case NODE_OPTIONAL_TYPE:
        written_type(c, node->as.value);
        return cannot_check(c, node, node->length, "types with '?'");
    default:
        return simple_type(TYPE_ERROR);
    }
}

/* Adds the names in '<' and '>' to a scope. They fit everywhere, because they can't be checked yet. */
static void add_type_parameters(Checker* c, Scope* scope, const NodeList* list) {
    if (list->count == 0) return;
    cannot_check(c, list->first, list->first->length, "type parameters");
    for (const Node* node = list->first; node != NULL; node = node->next) {
        TypeName* type_name = POOL_NEW(&c->pool, TypeName);
        type_name->name     = node->as.name;
        type_name->type     = simple_type(TYPE_ERROR);
        type_name->next     = scope->type_names;
        scope->type_names   = type_name;
    }
}

/* ── Forward declarations for code, which can contain each other ── */
static Type* expression(Checker* c, const Node* node, const Want* want);
static Type* block(Checker* c, const Node* node, const Want* want);
static Type* statements(Checker* c, const Node* node, const Want* want);
static Type* variable_value(Checker* c, const Node* node, Type* written);

static void condition(Checker* c, const Node* node, const char* what) {
    Want want = {.use = NEEDED, .type = simple_type(TYPE_BOOL), .what = what};
    expression(c, node, &want);
}

/* ── Functions ── */

static const Node* parameter_of(const Function* function, int position) {
    const Node* node = function->node->as.function.parameters.first;
    while (position-- > 0) node = node->next;
    return node;
}

/* Finds the type of a parameter, for which a function type can already be known from where the function is used. */
static Type* parameter_type(Checker* c, const Node* node, Type* self, Type* known) {
    const Token* name = &node->as.name;
    if (self != NULL) return self;
    if (node->as.annotation != NULL) {
        Type* type = written_type(c, node->as.annotation);
        Want  want = {.use = NEEDED, .type = known, .what = "In the function needed here, %N", .name = name};
        if (known != NULL) finish(c, node->as.annotation, type, &want);
        return type;
    }
    if (known != NULL && !is_kind(known, TYPE_UNKNOWN)) return known;
    if (is_self(name)) report_token(c, name, "self has a type only as the first parameter of a method");
    else               report_token(c, name, "%N needs a type, as in %N: number", name, name);
    if (known != NULL) quiet(known);
    return simple_type(TYPE_ERROR);
}

/*
 * Prepares a function: finds its type, except for a result that has to be worked
 * out. `self` is the type of that parameter if this is a method, or else NULL.
 * `known` is the type needed where the function is used, an error or NULL.
 */
static Function* new_function(Checker* c, const Node* node, const Token* name, Scope* outer, Type* self, Type* known) {
    const NodeList* parameters = &node->as.function.parameters;
    bool            lost       = known != NULL && known->kind == TYPE_ERROR;
    Function*       function   = POOL_NEW(&c->pool, Function);
    function->node  = node;
    function->scope = new_scope(c, outer);
    if (name != NULL) function->name = *name;
    add_type_parameters(c, function->scope, &node->as.function.type_parameters);

    Scope* scope = c->scope;
    c->scope     = function->scope;
    Type* type   = function_type(&c->types, parameters->count);
    int   i      = 0;
    for (const Node* parameter = parameters->first; parameter != NULL; parameter = parameter->next, i++) {
        bool is_first_self = i == 0 && self != NULL && is_self(&parameter->as.name);
        if (is_first_self) function->has_self = true;
        Type* needed = lost ? known : known != NULL ? known->as.function.parameters[i] : NULL;
        type->as.function.parameters[i] = parameter_type(c, parameter, is_first_self ? self : NULL, needed);
    }

    if (node->as.function.result != NULL) {
        type->as.function.result = written_type(c, node->as.function.result);
    } else if (node->as.function.body->type == NODE_BLOCK) {
        type->as.function.result = simple_type(TYPE_NOTHING);
    }
    c->scope                = scope;
    function->code.start    = node->start;
    type->as.function.about = function;
    function->type          = type;
    return function;
}

/* What the result of a function must be. */
static Want result_want(const Function* function, Type* type) {
    bool named = function->name.length > 0;
    return (Want){.use = NEEDED, .type = type, .name = &function->name,
                  .what = named ? "The result of %N" : "The result of this function"};
}

/* The result of a function with '=', from the value after that and from what each `return` gives. */
static Type* found_result(Checker* c, const Function* function, Type* value) {
    Type* returned = c->context->result;
    value          = settled(value);
    if (returned == NULL) return is_kind(value, TYPE_NEVER) ? simple_type(TYPE_NOTHING) : value;
    if (is_lost(value)) return returned;

    const Node* body = function->node->as.function.body;
    if (is_kind(returned, TYPE_NOTHING) != is_kind(value, TYPE_NOTHING)) {
        report(c, body, "This function can give back a value or nothing, but not one or the other");
    } else if (fit(returned, value) != FITS) {
        Want want = result_want(function, returned);
        want.like = ", like after the first return";
        report_mismatch(c, body, value, &want);
    }
    return returned;
}

/* Checks the code of a function, unless that was already done. */
static void check_function(Checker* c, Function* function) {
    if (function->progress != NOT_STARTED) return;
    function->progress = STARTED;

    const Node* node   = function->node;
    const Node* body   = node->as.function.body;
    Type*       type   = function->type;
    Type*       result = type->as.function.result;
    Context  context       = {.function = function, .finds_result = result == NULL, .code = &function->code};
    Context* outer_context = c->context;
    Scope*   outer_scope   = c->scope;
    c->context             = &context;
    c->scope               = function->scope;
    c->scope->context      = &context;

    int i = 0;
    for (const Node* parameter = node->as.function.parameters.first; parameter != NULL; parameter = parameter->next)
        add_variable(c, c->scope, &parameter->as.name, type->as.function.parameters[i++]);
    if (node->as.function.needs != NULL) condition(c, node->as.function.needs, "The condition after needs");

    Want want = result_want(function, result);
    if (body->type == NODE_BLOCK) {
        bool gives_nothing   = is_kind(result, TYPE_NOTHING);
        Type* value          = statements(c, body, gives_nothing ? &DROP : &want);
        function->last_value = value;
    } else if (result == NULL) {
        function->last_value = found_result(c, function, expression(c, body, &ANY_RESULT));
        /* It is an error by now if the function needs its own result. */
        if (type->as.function.result == NULL) type->as.function.result = function->last_value;
    } else if (is_kind(result, TYPE_ERROR)) {
        function->last_value = expression(c, body, &ANY_RESULT);
    } else if (is_kind(result, TYPE_NOTHING)) {
        Type* value = expression(c, body, &ANY_RESULT);
        if (is_value_type(value))
            report(c, body, "The function needed here gives nothing back, but this is %T. "
                            "Put it in { } to drop it", value);
    } else {
        expression(c, body, &want);
    }

    c->context         = outer_context;
    c->scope           = outer_scope;
    function->progress = DONE;
}

/* Returns the type of a function, whose result it works out if it has to. */
static Type* type_of_function(Checker* c, Function* function) {
    Type* type = function->type;
    if (type->as.function.result != NULL) return type;
    /* In a block, the code of a method can use variables that the checker doesn't know before it gets there. */
    bool can_jump = function->scope->outer->outer == &c->globals || function->scope->outer == &c->globals;
    if (function->progress == NOT_STARTED && can_jump && c->depth <= JUMP_DEPTH_MAX) {
        check_function(c, function);
        return type;
    }
    const Token* name  = &function->name;
    TypeError*   error = report_token(c, name, function->progress == STARTED
        ? "%N calls itself, so its result needs a written type"
        : "%N is used before this line, so its result needs a written type", name);
    error->about             = function;
    error->asks_for_result   = true;
    type->as.function.result = simple_type(TYPE_ERROR);
    return type;
}

/*
 * A function without a name. It takes what isn't written of its type from `want`.
 */
static Type* function_value(Checker* c, const Node* node, const Want* want) {
    Type* known = want->use != DROPPED && want->type != NULL ? settled(want->type) : NULL;
    if (known != NULL && known->kind != TYPE_FUNCTION && known->kind != TYPE_ERROR) known = NULL;

    int mistakes = c->errors.count;
    int count    = node->as.function.parameters.count;
    if (known != NULL && known->kind == TYPE_FUNCTION && known->as.function.count != count) {
        report(c, node, "The function needed here takes %A, but this one takes %A", known->as.function.count, count);
        known = simple_type(TYPE_ERROR);
    }
    Function* function = new_function(c, node, NULL, c->scope, NULL, known);
    Type*     type     = function->type;
    becomes_value(c, &function->code);

    if (known != NULL && known->kind == TYPE_FUNCTION) {
        Type*       needed  = known->as.function.result;
        Type*       result  = type->as.function.result;
        const Node* written = node->as.function.result;
        if (written != NULL) {
            if (is_kind(needed, TYPE_NOTHING))
                report(c, written, "The function needed here gives nothing back, so there can be no '->'");
            else if (fit(needed, result) != FITS)
                report(c, written, "The function needed here gives back %T, but this one gives back %T", needed, result);
        } else if (result == NULL) {
            if (!is_kind(needed, TYPE_ERROR)) type->as.function.result = needed;
        } else if (is_kind(needed, TYPE_NOTHING)) {
            function->must_give_nothing = true;
        } else if (is_value_type(needed)) {
            report(c, node, "The function needed here gives back %T, so add '-> %Y' after the parameters", needed, needed);
            type->as.function.result = needed;
        }
    }
    bool wrong = c->errors.count > mistakes;
    check_function(c, function);
    return wrong ? simple_type(TYPE_ERROR) : type;
}

/* `return value;` or `return;`. */
static void return_statement(Checker* c, const Node* node) {
    const Node* value    = node->as.value;
    Function*   function = c->context != NULL ? c->context->function : NULL;
    has_effect(c, node);
    if (function == NULL) {
        report(c, node, "A return can't be in the default of a field");
        Want any = anything();
        if (value != NULL) expression(c, value, &any);
        return;
    }

    Type* result = function->type->as.function.result;
    if (c->context->finds_result) {
        Type* first = c->context->result;
        if (value == NULL) {
            if (first == NULL) c->context->result = simple_type(TYPE_NOTHING);
            else if (is_value_type(first))
                report(c, node, "This gives nothing back, but the first return of this function gives %T", first);
            return;
        }
        if (first != NULL && is_kind(first, TYPE_NOTHING)) {
            report(c, node, "This gives back a value, but the first return of this function gives nothing");
            first = simple_type(TYPE_ERROR);
        }
        Want want  = result_want(function, first);
        want.like  = ", like after the first return";
        Type* type = expression(c, value, &want);
        if (first == NULL || is_kind(first, TYPE_ERROR)) c->context->result = kept(type);
        return;
    }
    if (is_kind(result, TYPE_NOTHING)) {
        if (value == NULL) return;
        Type* type = expression(c, value, &ANY_VALUE);
        if (function->returns_value || !is_value_type(type)) return;
        function->returns_value = true; /* one mistake, however many times it returns */
        if (function->must_give_nothing) {
            report(c, value, "The function needed here gives nothing back, but this return gives %T", type);
            return;
        }
        const char* arrow = has_gaps(type) ? "Add '->' and its type after the parameters"
                                           : "Add '-> %Y' after the parameters";
        Text text = {.pool = &c->pool};
        add_text(&text, "This gives back %T, but the function has no '->'. ", type);
        add_text(&text, arrow, type);
        report_text(c, value->start, value->length, &text);
        return;
    }
    Want want = result_want(function, result);
    if (value != NULL) {
        expression(c, value, &want);
    } else if (!is_kind(result, TYPE_ERROR)) {
        Text text = {.pool = &c->pool};
        add_what(&text, &want);
        add_text(&text, " must be %T, but this return gives nothing back", result);
        report_text(c, node->start, node->length, &text);
    }
}

/* ── Structs ── */

static Field* find_field(const StructInfo* info, const Token* name) {
    for (int i = 0; i < info->field_count; i++) {
        if (identifiers_equal(&info->fields[i].name, name)) return &info->fields[i];
    }
    return NULL;
}

static Function* find_method(const StructInfo* info, const Token* name) {
    for (Function* method = info->methods; method != NULL; method = method->next_method) {
        if (identifiers_equal(&method->name, name)) return method;
    }
    return NULL;
}

/* Checks the default of a field, unless that was already done. */
static void check_default(Checker* c, StructInfo* info, Field* field) {
    if (field->progress != NOT_STARTED || field->node->as.value == NULL) return;
    field->progress = STARTED;

    Context  context       = {.function = NULL, .code = &info->defaults};
    Context* outer_context = c->context;
    Scope*   outer_scope   = c->scope;
    c->context             = &context;
    c->scope               = new_scope(c, info->scope);

    Want  want = {.use = NEEDED, .type = field->type, .what = "%N", .name = &field->name};
    Type* type = expression(c, field->node->as.value, &want);
    if (field->type == NULL) field->type = kept(type);

    c->context      = outer_context;
    c->scope        = outer_scope;
    field->progress = DONE;
}

static Type* type_of_field(Checker* c, StructInfo* info, Field* field) {
    if (field->type != NULL) return field->type;
    if (field->progress == NOT_STARTED && info->scope->outer == &c->globals && c->depth <= JUMP_DEPTH_MAX) {
        check_default(c, info, field);
        return field->type;
    }
    const Token* name = &field->name;
    report_token(c, name, field->progress == STARTED ? "The default of %N uses %N itself, so it needs a written type"
                                                     : "%N is used before this line, so it needs a written type", name, name);
    field->type = simple_type(TYPE_ERROR);
    return field->type;
}

/* Finds the type of a method that `node` gets or calls. */
static Type* use_method(Checker* c, const Node* node, Function* method) {
    const Token* name = &node->as.name;
    if (c->context == NULL && method->code.global_method != NULL && c->statement->start < method->declaration->start)
        report_token(c, name, "%N is only defined on line %d, so it can't be called yet when this runs", name,
                     method->name.line);
    else
        calls_code(c, node, &method->code);
    return type_of_function(c, method);
}

static Type* no_member(Checker* c, const StructInfo* info, const Token* name) {
    report_token(c, name, "%N has no field or method called %N", &info->name, name);
    return simple_type(TYPE_ERROR);
}

/* `left.name`, but not in front of brackets. */
static Type* get_field(Checker* c, const Node* node, Type* left) {
    const Token* name   = &node->as.name;
    bool         itself = is_kind(left, TYPE_STRUCT_ITSELF);
    if (!itself) left = finish(c, node->left, left, &ANY_VALUE);
    left = settled(left);
    if (is_lost(left)) return simple_type(TYPE_ERROR);
    if (left->kind == TYPE_UNKNOWN) return report_unknown(c, node->left, left);
    if (!itself && left->kind != TYPE_STRUCT) {
        report(c, node->left, "Only structs have fields and methods, but this is %T", left);
        return simple_type(TYPE_ERROR);
    }

    StructInfo* info   = left->as.structure.info;
    Field*      field  = find_field(info, name);
    Function*   method = find_method(info, name);
    if (field != NULL && !itself) return type_of_field(c, info, field);
    if (field != NULL) {
        report_token(c, name, "%N is the struct itself, and only its values have the field %N", &info->name, name);
    } else if (method == NULL) {
        return no_member(c, info, name);
    } else if (itself && !method->has_self) {
        becomes_value(c, &method->code);
        return use_method(c, node, method);
    } else if (method->has_self) {
        report_token(c, name, "%N is a method, so it can only be called on a value, as in value.%N()", name, name);
    } else {
        report_token(c, name, "%N has no self, so it belongs to the struct: %N.%N", name, &info->name, name);
    }
    return simple_type(TYPE_ERROR);
}

static Type* set_field(Checker* c, const Node* node, Type* left) {
    const Token* name  = &node->as.name;
    Want         want  = {.use = NEEDED, .type = simple_type(TYPE_ERROR), .what = "%N", .name = name};
    bool         itself = is_kind(left, TYPE_STRUCT_ITSELF);
    if (!itself) left = settled(finish(c, node->left, left, &ANY_VALUE));
    if (left->kind == TYPE_UNKNOWN) left = report_unknown(c, node->left, left);

    if (itself) {
        const Token* struct_name = &settled(left)->as.structure.name;
        report(c, node->left, "%N is the struct itself, and only the fields of its values can be changed", struct_name);
    } else if (left->kind == TYPE_STRUCT) {
        StructInfo* info  = left->as.structure.info;
        Field*      field = find_field(info, name);
        if (field != NULL)                       want.type = type_of_field(c, info, field);
        else if (find_method(info, name) != NULL) report_token(c, name, "%N is a method, so it can't be changed", name);
        else                                      report_token(c, name, "%N has no field called %N", &info->name, name);
    } else if (!is_lost(left)) {
        report(c, node->left, "Only structs have fields, but this is %T", left);
    }
    Type* value = expression(c, node->as.value, &want);
    has_effect(c, node);
    return is_lost(want.type) || is_lost(value) ? simple_type(TYPE_ERROR) : want.type;
}

/* `Name { field: value, ... }`. */
static Type* struct_value(Checker* c, const Node* node, Type* left) {
    left             = settled(left);
    StructInfo* info = left->kind == TYPE_STRUCT_ITSELF ? left->as.structure.info : NULL;
    u8          given[(UINT8_MAX + 1) / 8] = {0};
    if (info == NULL && !is_lost(left))
        report(c, node->left, "%N isn't a struct, so it can't create a value with { }", &node->left->as.name);

    for (const Node* part = node->as.parts.first; part != NULL; part = part->next) {
        const Token* name  = &part->as.name;
        Field*       field = info != NULL ? find_field(info, name) : NULL;
        Want         want  = {.use = NEEDED, .type = simple_type(TYPE_ERROR), .what = "%N", .name = name};
        if (field != NULL) {
            int position = (int)(field - info->fields);
            if (given[position / 8] & (1 << position % 8)) report_token(c, name, "%N already has a value here", name);
            else                                           want.type = type_of_field(c, info, field);
            given[position / 8] |= (u8)(1 << position % 8);
        } else if (info != NULL) {
            report_token(c, name, "%N has no field called %N", &info->name, name);
        }
        expression(c, part->as.value, &want);
    }
    if (info == NULL) return simple_type(TYPE_ERROR);

    Text missing       = {.pool = &c->pool};
    bool uses_defaults = false;
    for (int i = 0; i < info->field_count; i++) {
        const Field* field = &info->fields[i];
        if (given[i / 8] & (1 << i % 8)) continue;
        if (field->node->as.value == NULL) {
            add_text(&missing, missing.length > 0 ? ", %N" : "%N", &field->name);
        } else {
            uses_defaults = true;
        }
    }
    if (uses_defaults && (info->defaults.calls != NULL || info->defaults.calls_any || !info->defaults_checked))
        calls_code(c, node, &info->defaults);
    if (missing.length > 0) report(c, node->left, "This %N needs a value for %s", &info->name, missing.chars);
    return info->type;
}

/* ── Calls ── */

/* Checks arguments that belong to no parameter. */
static void other_arguments(Checker* c, const Node* argument) {
    Want any = anything();
    for (; argument != NULL; argument = argument->next) expression(c, argument, &any);
}

/* The parameters of a function from position `first` on, as in "(name: string, age: number)". */
static void add_parameters(Text* text, const Type* type, int first) {
    const Function* function = type->as.function.about;
    text_add_string(text, "(");
    for (int i = first; i < type->as.function.count; i++) {
        if (i > first) text_add_string(text, ", ");
        Type* parameter = type->as.function.parameters[i];
        if (function != NULL) add_text(text, "%N", &parameter_of(function, i)->as.name);
        if (function != NULL && is_kind(parameter, TYPE_ERROR)) continue;
        if (function != NULL) text_add_string(text, ": ");
        write_type(text, parameter, false);
    }
    text_add_string(text, ")");
}

/*
 * Checks the call in `node` of a function whose first `skip` parameters aren't given
 * as arguments. `name` is that of the function, or NULL. The caller tells which code
 * this runs.
 */
static Type* call_function(Checker* c, const Node* node, Type* type, const Token* name, int skip) {
    const Function* function = type->as.function.about;
    int             expected = type->as.function.count - skip;
    int             count    = node->as.parts.count;
    const Node*     argument = node->as.parts.first;
    const Node*     extra    = NULL;

    for (int i = 0; argument != NULL; argument = argument->next, i++) {
        if (i == expected) {
            extra = argument;
            break;
        }
        Want want = {.use = NEEDED, .type = type->as.function.parameters[skip + i],
                     .what = "Argument %d", .position = i + 1};
        if (function != NULL) {
            want.what = "%N";
            want.name = &parameter_of(function, skip + i)->as.name;
        }
        expression(c, argument, &want);
    }
    other_arguments(c, extra);

    if (count != expected) {
        Text text = {.pool = &c->pool};
        if (name != NULL) add_text(&text, "%N", name);
        else              add_text(&text, "This function");
        add_text(&text, " takes %A ", expected);
        if (expected > 0) add_parameters(&text, type, skip);
        else              text.length--;
        add_text(&text, ", but gets %d here", count);
        if (extra != NULL)     report_text(c, extra->start, extra->length, &text);
        else if (name != NULL) report_text(c, name->start, name->length, &text);
        else                   report_text(c, node->left->start, node->left->length, &text);
    }
    c->called      = type->as.function.about;
    c->called_name = name;
    return type->as.function.result;
}

static Type* wrong_argument(Checker* c, const Node* node, Type* type, const char* rule) {
    if (type->kind == TYPE_UNKNOWN) return report_unknown(c, node, type);
    if (!is_lost(type)) report(c, node, "%s, but this is %T", rule, type);
    return simple_type(TYPE_ERROR);
}

static Type* call_built_in(Checker* c, const Node* node, BuiltIn built_in) {
    const Token* name     = &node->left->as.name;
    const Node*  first    = node->as.parts.first;
    int          expected = built_in == BUILT_IN_PUSH || built_in == BUILT_IN_HAS ? 2 : 1;
    if (node->as.parts.count != expected) {
        report_token(c, name, "%N takes %A, but gets %d here", name, expected, node->as.parts.count);
        other_arguments(c, first);
        return simple_type(TYPE_ERROR);
    }

    Type* type   = settled(expression(c, first, &ANY_VALUE));
    Type* result = simple_type(TYPE_NOTHING);
    Want  second = anything();
    switch (built_in) {
    case BUILT_IN_PRINT:
        break;
    case BUILT_IN_PUSH:
        if (type->kind == TYPE_LIST) second.type = type->as.collection.element;
        else                         result = wrong_argument(c, first, type, "push adds to a list");
        second.what = "A new element of this list";
        has_effect(c, node);
        break;
    case BUILT_IN_LEN:
        result = simple_type(TYPE_NUMBER);
        if (type->kind != TYPE_STRING && type->kind != TYPE_LIST && type->kind != TYPE_MAP)
            result = wrong_argument(c, first, type, "len takes a string, a list or a map");
        break;
    case BUILT_IN_HAS:
        result = simple_type(TYPE_BOOL);
        if (type->kind == TYPE_MAP) second.type = type->as.collection.key;
        else                        result = wrong_argument(c, first, type, "has looks for a key in a map");
        second.what = "A key of this map";
        break;
    }
    if (expected == 2 && is_kind(expression(c, first->next, &second), TYPE_ERROR)) result = simple_type(TYPE_ERROR);
    c->called      = NULL;
    c->called_name = name;
    return result;
}

/* The name of what a node calls or gets, or NULL if it has none. */
static const Token* name_of(const Node* node) {
    return node->type == NODE_VARIABLE || node->type == NODE_GET_FIELD ? &node->as.name : NULL;
}

/* `left(...)`. */
static Type* call(Checker* c, const Node* node, Type* left) {
    const Node* callee = node->left;
    left               = settled(left);
    if (left->kind == TYPE_BUILT_IN) return call_built_in(c, node, left->as.built_in);
    if (left->kind == TYPE_STRUCT_ITSELF) {
        const Token* name = &left->as.structure.name;
        report(c, callee, "%N is a struct, so its values are created with their fields: %N { ... }", name, name);
        left = simple_type(TYPE_ERROR);
    }
    left = settled(finish(c, callee, left, &ANY_VALUE));
    if (left->kind == TYPE_FUNCTION) {
        const Variable* variable = callee->type == NODE_VARIABLE ? find_variable(c, &callee->as.name) : NULL;
        calls_code(c, node, variable != NULL && variable->function != NULL ? &variable->function->code : NULL);
        return call_function(c, node, left, name_of(callee), 0);
    }
    if (left->kind == TYPE_UNKNOWN) report_unknown(c, callee, left);
    else if (!is_lost(left))        report(c, callee, "Only functions can be called, but this is %T", left);
    other_arguments(c, node->as.parts.first);
    return simple_type(TYPE_ERROR);
}

/* `left.name(...)`. */
static Type* invoke(Checker* c, const Node* node, Type* left) {
    const Token* name = &node->as.name;
    left              = settled(left);
    if (left->kind == TYPE_STRUCT || left->kind == TYPE_STRUCT_ITSELF) {
        StructInfo* info   = left->as.structure.info;
        Function*   method = find_method(info, name);
        bool        itself = left->kind == TYPE_STRUCT_ITSELF;
        if (method != NULL && method->has_self != itself)
            return call_function(c, node, use_method(c, node, method), name, itself ? 0 : 1);
        if (method != NULL) {
            if (itself) report_token(c, name, "%N has self, so it is called on a value and not on %N itself", name, &info->name);
            else        report_token(c, name, "%N has no self, so it is called on the struct: %N.%N()", name, &info->name, name);
            other_arguments(c, node->as.parts.first);
            return simple_type(TYPE_ERROR);
        }
    }
    /* A field can hold a function, too. */
    Type* type = settled(get_field(c, node, left));
    if (type->kind == TYPE_FUNCTION) {
        calls_code(c, node, NULL);
        return call_function(c, node, type, name, 0);
    }
    if (type->kind == TYPE_UNKNOWN) {
        report_unknown(c, node->left, type);
    } else if (!is_lost(type)) {
        report_token(c, name, "Only functions can be called, but %N is %T", name, type);
    }
    other_arguments(c, node->as.parts.first);
    return simple_type(TYPE_ERROR);
}

/* ── Variables ── */

/* Checks a top-level variable and finds its type, unless that was already done. */
static void check_global(Checker* c, Variable* variable) {
    if (variable->progress != NOT_STARTED) return;
    variable->progress = STARTED;

    Context* outer_context = c->context;
    Scope*   outer_scope   = c->scope;
    c->context             = NULL;
    c->scope               = &c->globals;
    const Node* statement  = c->statement;
    c->statement           = variable->node;
    Type* type             = variable_value(c, variable->node, variable->type);
    if (variable->type == NULL) variable->type = type;

    c->statement       = statement;
    c->context         = outer_context;
    c->scope           = outer_scope;
    variable->progress = DONE;
}

static Type* type_of_variable(Checker* c, Variable* variable) {
    if (variable->ambiguous) return simple_type(TYPE_ERROR);
    if (variable->function != NULL) return type_of_function(c, variable->function);
    if (variable->type != NULL) return variable->type;
    if (variable->progress == NOT_STARTED && c->depth <= JUMP_DEPTH_MAX) {
        check_global(c, variable);
        return variable->type;
    }
    const Token* name = &variable->name;
    report_token(c, name, variable->progress == STARTED ? "The value of %N uses %N itself, so it needs a written type"
                                                        : "%N is used before this line, so it needs a written type",
                 name, name);
    variable->type = simple_type(TYPE_ERROR);
    return variable->type;
}

/* Finds the variable with a name, or reports that there is none and returns NULL. */
static Variable* existing_variable(Checker* c, const Token* name) {
    Variable* variable = find_variable(c, name);
    if (variable != NULL) return variable;
    const Node* later = find_further_down(c, name);
    if (later != NULL)
        report_token(c, name, "%N is only defined on line %d, and in a block a name can only be used after its definition",
                     name, later->as.name.line);
    else
        report_token(c, name, "There is nothing called %N", name);
    return NULL;
}

static Type* variable_use(Checker* c, const Node* node) {
    Variable* variable = existing_variable(c, &node->as.name);
    if (variable == NULL) return simple_type(TYPE_ERROR);
    bool is_called = node->outer != NULL && node->outer->type == NODE_CALL;
    if (variable->function != NULL && !is_called) becomes_value(c, &variable->function->code);
    return type_of_variable(c, variable);
}

static Type* assignment(Checker* c, const Node* node) {
    const Token* name     = &node->as.name;
    Variable*    variable = existing_variable(c, name);
    Type*        type     = variable != NULL ? settled(type_of_variable(c, variable)) : simple_type(TYPE_ERROR);
    if (type->kind == TYPE_STRUCT_ITSELF || type->kind == TYPE_BUILT_IN) {
        report_token(c, name, type->kind == TYPE_BUILT_IN ? "%N is built in, so it can't be changed"
                                                          : "%N is a struct, so it can't be changed", name);
        type = simple_type(TYPE_ERROR);
    }
    if (variable != NULL && variable->function != NULL) variable->function->code.is_replaced = true;
    Want  want  = {.use = NEEDED, .type = type, .what = "%N", .name = name};
    Type* value = expression(c, node->as.value, &want);
    has_effect(c, node);
    return is_lost(value) ? simple_type(TYPE_ERROR) : type;
}

/* ── Lists and maps ── */

/*
 * One element, key or value of a list or map. `*type` is what the ones before it
 * have, or NULL. `known` tells that it comes from outside of the list or map.
 */
static void element(Checker* c, const Node* node, const char* what, Type** type, bool known) {
    Want want = {.use = NEEDED, .type = *type, .what = what, .like = known ? NULL : ", like the first one"};
    if (*type != NULL && !known && is_kind(*type, TYPE_ERROR)) want.type = NULL; /* the first one had a mistake */
    Type* found = expression(c, node, &want);
    if (want.type == NULL) *type = kept(found);
}

static Type* list(Checker* c, const Node* node, const Want* want) {
    Type* known = want->type != NULL ? settled(want->type) : NULL;
    Type* type  = known != NULL && known->kind == TYPE_LIST ? known->as.collection.element
                : known != NULL && known->kind == TYPE_ERROR ? known : NULL;
    bool  is_known = type != NULL;
    for (const Node* part = node->as.parts.first; part != NULL; part = part->next)
        element(c, part, "Each element of this list", &type, is_known);
    if (type == NULL) type = unknown_type(&c->types, node);
    return list_type(&c->types, type);
}

static Type* map(Checker* c, const Node* node, const Want* want) {
    Type* known = want->type != NULL ? settled(want->type) : NULL;
    Type* key   = NULL;
    Type* value = NULL;
    if (known != NULL && known->kind == TYPE_MAP) {
        key   = known->as.collection.key;
        value = known->as.collection.element;
    } else if (known != NULL && known->kind == TYPE_ERROR) {
        key = value = known;
    }
    bool is_known = key != NULL;
    for (const Node* entry = node->as.parts.first; entry != NULL; entry = entry->next) {
        element(c, entry->as.key, "Each key of this map", &key, is_known);
        if (!fits_as_key(key)) {
            report(c, entry->as.key, "A map key must be a string, a number or a bool, but this is %T", key);
            key = simple_type(TYPE_ERROR);
        }
        element(c, entry->as.value, "Each value of this map", &value, is_known);
    }
    if (key == NULL) {
        key   = unknown_type(&c->types, node);
        value = unknown_type(&c->types, node);
        fits_as_key(key);
    }
    return map_type(&c->types, key, value);
}

/* The key in `left[key]`. Returns the type of the element. */
static Type* index_key(Checker* c, const Node* node, Type* left) {
    left      = settled(finish(c, node->left, left, &ANY_VALUE));
    Want want = anything();
    if (left->kind == TYPE_LIST || left->kind == TYPE_MAP) {
        want.type = left->kind == TYPE_LIST ? simple_type(TYPE_NUMBER) : left->as.collection.key;
        want.what = left->kind == TYPE_LIST ? "A position in a list" : "A key of this map";
        expression(c, node->as.key, &want);
        return left->as.collection.element;
    }
    if (left->kind == TYPE_UNKNOWN) report_unknown(c, node->left, left);
    else if (!is_lost(left))        report(c, node->left, "Only lists and maps have elements, but this is %T", left);
    expression(c, node->as.key, &want);
    return simple_type(TYPE_ERROR);
}

static Type* set_index(Checker* c, const Node* node, Type* left) {
    bool  is_map = is_kind(left, TYPE_MAP);
    Type* type   = index_key(c, node, left);
    Want  want   = {.use = NEEDED, .type = type, .what = is_map ? "A value of this map" : "An element of this list"};
    Type* value = expression(c, node->as.value, &want);
    has_effect(c, node);
    return is_lost(value) ? simple_type(TYPE_ERROR) : type;
}

/* ── Operators ── */

static Token operator_name(TokenType op) {
    const char* text = "";
    switch (op) {
    case TokenPlus:         text = "+";  break;
    case TokenMinus:        text = "-";  break;
    case TokenStar:         text = "*";  break;
    case TokenSlash:        text = "/";  break;
    case TokenLess:         text = "<";  break;
    case TokenLessEqual:    text = "<="; break;
    case TokenGreater:      text = ">";  break;
    case TokenGreaterEqual: text = ">="; break;
    case TokenEqualEqual:   text = "=="; break;
    case TokenNotEqual:     text = "!="; break;
    default:                break;
    }
    return (Token){.type = op, .start = text, .length = (int)strlen(text)};
}

/* `left + right`, where both are numbers or both are strings. */
static Type* addition(Checker* c, const Node* node, Type* left) {
    const char* rule  = "'+' adds two numbers or two strings";
    Want        right = {.use = NEEDED, .wording = COMPARE, .what = rule};
    left              = settled(finish(c, node->left, left, &ANY_VALUE));
    if (left->kind == TYPE_NUMBER || left->kind == TYPE_STRING) {
        right.type = left;
        return is_lost(expression(c, node->as.value, &right)) ? simple_type(TYPE_ERROR) : left;
    }
    if (left->kind == TYPE_UNKNOWN) {
        Type* type = settled(expression(c, node->as.value, &ANY_VALUE));
        left       = settled(left);
        if (type->kind == TYPE_UNKNOWN) return report_unknown(c, node->left, left);
        if (type->kind == TYPE_NUMBER || type->kind == TYPE_STRING) {
            Want same = {.use = NEEDED, .type = type, .wording = RULE, .what = rule};
            return kept(finish(c, node->left, left, &same));
        }
        if (is_lost(type)) quiet(left);
        else               report(c, node->as.value, "%s, but this is %T", rule, type);
        return simple_type(TYPE_ERROR);
    }
    if (!is_lost(left)) report(c, node->left, "%s, but this is %T", rule, left);
    right = anything();
    expression(c, node->as.value, &right);
    return simple_type(TYPE_ERROR);
}

static Type* binary(Checker* c, const Node* node, Type* left) {
    TokenType op   = node->as.op;
    Token     name = operator_name(op);
    if (op == TokenPlus) return addition(c, node, left);
    if (op == TokenEqualEqual || op == TokenNotEqual) {
        left       = kept(finish(c, node->left, left, &ANY_VALUE));
        Want right = {.use = NEEDED, .type = left, .wording = COMPARE,
                      .what = "'%N' compares two values of the same type", .name = &name};
        Type* type = expression(c, node->as.value, &right);
        return is_lost(left) || is_lost(type) ? simple_type(TYPE_ERROR) : simple_type(TYPE_BOOL);
    }
    bool  compares = op != TokenMinus && op != TokenStar && op != TokenSlash;
    Want  number   = {.use = NEEDED, .type = simple_type(TYPE_NUMBER), .wording = RULE,
                      .what = "'%N' needs two numbers", .name = &name};
    left           = finish(c, node->left, left, &number);
    Type* right    = expression(c, node->as.value, &number);
    if (is_lost(left) || is_lost(right)) return simple_type(TYPE_ERROR);
    return simple_type(compares ? TYPE_BOOL : TYPE_NUMBER);
}

static Type* unary(Checker* c, const Node* node) {
    bool  minus = node->as.op == TokenMinus;
    Type* type  = simple_type(minus ? TYPE_NUMBER : TYPE_BOOL);
    Want  want  = {.use = NEEDED, .type = type, .wording = RULE,
                   .what = minus ? "'-' needs a number" : "'!' needs a bool"};
    return is_lost(expression(c, node->as.value, &want)) ? simple_type(TYPE_ERROR) : type;
}

/* All operands of a row of 'and' or 'or'. */
static Type* logical(Checker* c, const Node* node) {
    Type* result = simple_type(TYPE_BOOL);
    Want  want   = {.use = NEEDED, .type = result, .wording = RULE,
                    .what = node->type == NODE_AND ? "'and' needs a bool on both sides" : "'or' needs a bool on both sides"};
    for (const Node* part = node->as.parts.first; part != NULL; part = part->next) {
        if (is_kind(expression(c, part, &want), TYPE_ERROR)) result = simple_type(TYPE_ERROR);
    }
    return result;
}

/* ── if ── */

/* The place in a block that decides its value: the last statement, or the '}' if there is none. */
static const Node* end_of_block(const Node* block) {
    return block->as.parts.last != NULL ? block->as.parts.last : block;
}

/* Combines the types of the sides of an `if` whose value isn't used. If they differ, it has none. */
static Type* join_dropped(Type* joined, Type* side) {
    if (is_kind(joined, TYPE_NEVER)) return side;
    if (is_kind(side, TYPE_NEVER) || same_type(joined, side)) return joined;
    return simple_type(TYPE_NOTHING);
}

static Type* if_expression(Checker* c, const Node* node, const Want* want) {
    static const char NO_ELSE[] = "This if is used as a value, so it needs an else";
    bool  has_else = node->as.value != NULL;
    Type* joined   = simple_type(TYPE_NEVER);
    Want  side     = *want;
    if (!has_else && want->use == NEEDED) {
        Token word = {.start = node->start, .length = 2};
        report_token(c, &word, NO_ELSE);
        if (want->type != NULL) quiet(want->type);
        side = DROP;
    }

    const Node* branch = node->as.parts.first;
    while (true) {
        const Node* code = branch != NULL ? branch->as.arm.value : node->as.value;
        if (code == NULL) break;
        if (branch != NULL) condition(c, branch->as.arm.condition, "The condition of an if");
        Type* type = settled(block(c, code, &side));

        if (side.use == DROPPED) {
            joined = join_dropped(joined, type);
        } else if (is_lost(joined) && type->kind != TYPE_NEVER) {
            joined = type; /* the first side that tells something */
            if (side.type == NULL && is_value_type(type))
                side = (Want){.use = NEEDED, .type = type, .what = "Each side of an if", .like = ", like the first one"};
        } else if (is_kind(joined, TYPE_NOTHING) && is_value_type(type)) {
            report(c, end_of_block(code), "The first side of this if gives nothing back, but this one gives %T", type);
            joined = simple_type(TYPE_ERROR);
        }
        if (branch == NULL) break;
        branch = branch->next;
    }

    if (has_else) return joined;
    if (want->use == NEEDED) return simple_type(TYPE_ERROR);
    if (want->use == EITHER && is_value_type(joined)) {
        Token word = {.start = node->start, .length = 2};
        report_token(c, &word, NO_ELSE);
        return simple_type(TYPE_ERROR);
    }
    return is_kind(joined, TYPE_ERROR) ? joined : simple_type(TYPE_NOTHING);
}

/* ── All expressions ── */

/* Finds the type of an expression. `left` is that of its left part, if it has one. */
static Type* expression_after_left(Checker* c, const Node* node, Type* left, const Want* want) {
    switch (node->type) {
    case NODE_NUMBER:       return simple_type(TYPE_NUMBER);
    case NODE_STRING:       return simple_type(TYPE_STRING);
    case NODE_LITERAL:
        if (node->as.op == TokenNil) return cannot_check(c, node, node->length, "nil");
        return simple_type(TYPE_BOOL);
    case NODE_GROUPING:     return expression(c, node->as.value, want);
    case NODE_UNARY:        return unary(c, node);
    case NODE_BINARY:       return binary(c, node, left);
    case NODE_AND:
    case NODE_OR:           return logical(c, node);
    case NODE_VARIABLE:     return variable_use(c, node);
    case NODE_ASSIGN:       return assignment(c, node);
    case NODE_CALL:         return call(c, node, left);
    case NODE_GET_FIELD:    return get_field(c, node, left);
    case NODE_SET_FIELD:    return set_field(c, node, left);
    case NODE_INVOKE:       return invoke(c, node, left);
    case NODE_GET_INDEX:    return index_key(c, node, left);
    case NODE_SET_INDEX:    return set_index(c, node, left);
    case NODE_LIST:         return list(c, node, want);
    case NODE_MAP:          return map(c, node, want);
    case NODE_STRUCT_VALUE: return struct_value(c, node, left);
    case NODE_IF:           return if_expression(c, node, want);
    case NODE_FUNCTION:     return function_value(c, node, want);
    case NODE_MATCH:        return cannot_check(c, node, 5, "match");
    default:                return cannot_check(c, node, node->length, "this");
    }
}

static Type* expression(Checker* c, const Node* node, const Want* want) {
    const Node* part = node;
    Type*       type = NULL;
    c->depth++;
    while (part->left != NULL) part = part->left;
    for (; part != node; part = part->outer) type = expression_after_left(c, part, type, &ANY_VALUE);
    type = expression_after_left(c, node, type, want);
    c->depth--;
    /* These have passed on what is needed to the expressions in them. */
    if (node->type == NODE_GROUPING || node->type == NODE_IF) return type;
    return finish(c, node, type, want);
}

/* ── Statements ── */

/* The value of a `def`, with its written type or NULL. Returns the type that the variable has. */
static Type* variable_value(Checker* c, const Node* node, Type* written) {
    const Token* name = &node->as.name;
    if (node->as.value == NULL) {
        if (written == NULL) return cannot_check(c, node, node->length, "a variable without a value");
        if (!is_kind(written, TYPE_ERROR))
            report_token(c, name, "%N must be %T, but it has no value. Give it one with '='", name, written);
        return written;
    }
    Want  want = {.use = NEEDED, .type = written, .what = "%N", .name = name};
    Type* type = expression(c, node->as.value, &want);
    return written != NULL ? written : kept(type);
}

static Variable* find_declared(Variable* variable, const Node* node) {
    while (variable->node != node) variable = variable->next;
    return variable;
}

static void variable_declaration(Checker* c, const Node* node) {
    if (c->scope == &c->globals) {
        check_global(c, find_declared(c->globals.variables, node));
        return;
    }
    Type* written = node->as.annotation != NULL ? written_type(c, node->as.annotation) : NULL;
    add_variable(c, c->scope, &node->as.name, variable_value(c, node, written));
}

static void function_declaration(Checker* c, const Node* node) {
    if (c->scope == &c->globals) {
        check_function(c, find_declared(c->globals.variables, node)->function);
        return;
    }
    Function* function = new_function(c, node->as.value, &node->as.name, c->scope, NULL, NULL);
    add_variable(c, c->scope, &node->as.name, NULL)->function = function;
    check_function(c, function);
}

/* Checks the code of a method, which collect() has already prepared. */
static void method_declaration(Checker* c, const Node* node) {
    Function* method = c->scope->methods;
    while (method->declaration != node) method = method->next;

    /*
     * A method exists only once its line has run. In a block, nothing may have left the
     * block since the struct was declared, because code anywhere could use the method
     * then. For the top level see check_early_calls().
     */
    const TypeName* type_name = find_type_name_in(c->scope, &node->as.method.type);
    if (c->scope != &c->globals && type_name != NULL && type_name->info != NULL &&
        type_name->node->start < node->start && c->scope->last_effect != type_name->info->last_effect) {
        report_token(c, &method->name, "%N has to be defined before line %d, because it could already be needed after that",
                     &method->name, c->scope->last_effect->line);
    }
    check_function(c, method);
}

static void struct_declaration(Checker* c, const Node* node) {
    TypeName* type_name = c->scope->type_names;
    while (type_name->node != node) type_name = type_name->next;
    StructInfo* info  = type_name->info;
    info->last_effect = c->scope->last_effect;
    if (c->scope != &c->globals) add_variable(c, c->scope, &node->as.name, info->itself);
    for (int i = 0; i < info->field_count; i++) check_default(c, info, &info->fields[i]);
    info->defaults_checked = true;
}

static bool is_true(const Node* node) {
    while (node->type == NODE_GROUPING) node = node->as.value;
    return node->type == NODE_LITERAL && node->as.op == TokenTrue;
}

static void for_in_statement(Checker* c, const Node* node) {
    Type* type = settled(expression(c, node->as.loop.list, &ANY_VALUE));
    Type* item = simple_type(TYPE_ERROR);
    if      (type->kind == TYPE_LIST)    item = type->as.collection.element;
    else if (type->kind == TYPE_MAP)     item = type->as.collection.key;
    else if (type->kind == TYPE_UNKNOWN) report_unknown(c, node->as.loop.list, type);
    else if (!is_lost(type)) report(c, node->as.loop.list, "A for goes over a list or a map, but this is %T", type);

    Scope* outer = c->scope;
    c->scope     = new_scope(c, outer);
    add_variable(c, c->scope, &node->as.loop.name, item);
    block(c, node->as.loop.body, &DROP);
    c->scope = outer;
}

static void for_statement(Checker* c, const Node* node) {
    const Node* start = node->as.loop.start;
    Scope*      outer = c->scope;
    c->scope          = new_scope(c, outer);
    if (start != NULL && start->type == NODE_DEF_VARIABLE) variable_declaration(c, start);
    else if (start != NULL)                                expression(c, start->as.value, &DROP);
    if (node->as.loop.condition != NULL) condition(c, node->as.loop.condition, "The condition of a for");
    if (node->as.loop.step != NULL) expression(c, node->as.loop.step, &DROP);
    block(c, node->as.loop.body, &DROP);
    c->scope = outer;
}

/* Checks a statement that isn't an expression. Returns whether the code after it can't be reached. */
static bool statement(Checker* c, const Node* node) {
    switch (node->type) {
    case NODE_RETURN:
        return_statement(c, node);
        return true;
    case NODE_WHILE:
        condition(c, node->as.loop.condition, "The condition of a while");
        block(c, node->as.loop.body, &DROP);
        return is_true(node->as.loop.condition); /* only a return ends it */
    case NODE_FOR:
        for_statement(c, node);
        return node->as.loop.condition == NULL || is_true(node->as.loop.condition);
    case NODE_FOR_IN:       for_in_statement(c, node);     break;
    case NODE_DEF_VARIABLE: variable_declaration(c, node); break;
    case NODE_DEF_FUNCTION: function_declaration(c, node); break;
    case NODE_DEF_METHOD:   method_declaration(c, node);   break;
    case NODE_STRUCT:       struct_declaration(c, node);   break;
    case NODE_ENUM: /* reported by collect() */
        if (c->scope != &c->globals) add_variable(c, c->scope, &node->as.name, simple_type(TYPE_ERROR));
        break;
    default:
        cannot_check(c, node, node->length, "this");
        break;
    }
    return false;
}

/* ── Blocks ── */

/* Collects a struct or an enum of the current scope, but not yet what is in it. */
static void collect_type_name(Checker* c, const Node* node) {
    TypeName* type_name        = POOL_NEW(&c->pool, TypeName);
    type_name->name            = node->as.name;
    type_name->node            = node;
    type_name->type            = simple_type(TYPE_ERROR);
    type_name->scope           = new_scope(c, c->scope);
    type_name->parameter_count = node->as.type_parameters.count;
    type_name->next            = c->scope->type_names;
    c->scope->type_names       = type_name;
    if (built_in_type(&node->as.name) != NULL)
        report_token(c, &node->as.name, "%N is a built-in type, so this needs another name", &node->as.name);
    if (node->type == NODE_ENUM) {
        cannot_check(c, node, 4, "enums");
        for (const Node* part = node->as.type_parameters.first; part != NULL; part = part->next) {
            TypeName* parameter          = POOL_NEW(&c->pool, TypeName);
            parameter->name              = part->as.name;
            parameter->type              = simple_type(TYPE_ERROR);
            parameter->next              = type_name->scope->type_names;
            type_name->scope->type_names = parameter;
        }
        return;
    }
    add_type_parameters(c, type_name->scope, &node->as.type_parameters);

    StructInfo* info   = POOL_NEW(&c->pool, StructInfo);
    info->name         = node->as.name;
    info->node         = node;
    info->scope        = type_name->scope;
    info->defaults     = (Code){.start = node->start};
    info->field_count  = node->as.parts.count;
    info->fields       = POOL_ARRAY(&c->pool, Field, info->field_count);
    info->type         = POOL_NEW(&c->pool, Type);
    info->type->kind   = TYPE_STRUCT;
    info->type->as.structure.info = info;
    info->type->as.structure.name = info->name;
    info->itself       = POOL_NEW(&c->pool, Type);
    *info->itself      = *info->type;
    info->itself->kind = TYPE_STRUCT_ITSELF;
    type_name->info    = info;
    type_name->type    = info->type;
}

/* Finds the written types of the fields of a struct. */
static void collect_fields(Checker* c, const TypeName* type_name) {
    StructInfo* info  = type_name->info;
    Scope*      scope = c->scope;
    c->scope          = info->scope;
    int i             = 0;
    for (const Node* node = info->node->as.parts.first; node != NULL; node = node->next) {
        Field* field = &info->fields[i++];
        field->name  = node->as.name;
        field->node  = node;
        if (node->as.annotation != NULL) {
            field->type = written_type(c, node->as.annotation);
        } else if (node->as.value == NULL) {
            report_token(c, &field->name, "%N needs a type or a default, as in %N: number or %N = 0",
                         &field->name, &field->name, &field->name);
            field->type = simple_type(TYPE_ERROR);
        }
    }
    c->scope = scope;
}

/* Finds the struct that a method belongs to, or reports a mistake and returns NULL. */
static TypeName* type_of_method(Checker* c, const Node* node) {
    const Token* name      = &node->as.method.type;
    TypeName*    type_name = find_type_name_in(c->scope, name);
    if (type_name != NULL && type_name->node->start < node->start) return type_name;
    if (type_name != NULL) {
        report_token(c, name, "%N is only defined on line %d, and its methods have to come after that",
                     name, type_name->name.line);
        return NULL;
    }
    type_name = find_type_name(c, name);
    if (type_name == NULL || type_name->node == NULL)
        report_token(c, name, "There is no struct called %N", name);
    else if (type_name->info != NULL)
        report_token(c, name, "Methods of %N have to be in the same block as the struct, which is on line %d",
                     name, type_name->name.line);
    return NULL;
}

static void collect_method(Checker* c, const Node* node) {
    const Token* name      = &node->as.method.name;
    TypeName*    type_name = type_of_method(c, node);
    StructInfo*  info      = type_name != NULL ? type_name->info : NULL;
    Function*    method    = new_function(c, node->as.method.function, name,
                                          type_name != NULL ? type_name->scope : c->scope,
                                          info != NULL ? info->type : simple_type(TYPE_ERROR), NULL);
    method->declaration    = node;
    if (c->scope == &c->globals) method->code.global_method = method;
    method->next           = c->scope->methods;
    c->scope->methods      = method;
    if (info == NULL) return;

    const Function* other = find_method(info, name);
    if (find_field(info, name) != NULL) {
        report_token(c, name, "%N already has a field called %N", &info->name, name);
    } else if (other != NULL) {
        report_token(c, name, "%N already has a method called %N, on line %d", &info->name, name, other->name.line);
    } else {
        method->next_method = info->methods;
        info->methods       = method;
    }
}

/* Adds the name that a top-level statement defines, before any code is checked. */
static void collect_global(Checker* c, const Node* node) {
    const Token* name  = &node->as.name;
    Variable*    other = find_in_scope(&c->globals, name);
    bool built_in      = find_in_scope(&c->built_ins, name) != NULL;
    if (built_in)           report_token(c, name, "%N is built in, so this needs another name", name);
    else if (other != NULL) report_token(c, name, "%N is already defined on line %d", name, other->name.line);

    Variable* variable  = add_variable(c, &c->globals, name, NULL);
    variable->node      = node;
    variable->ambiguous = built_in || other != NULL;
    for (; other != NULL; other = other->next) {
        if (identifiers_equal(&other->name, name)) other->ambiguous = true;
    }
}

/* Finds the types of what the statements of the current scope define, as far as they are written. */
static void collect(Checker* c, const Node* node) {
    bool is_global  = c->scope == &c->globals;
    c->scope->block = node;
    for (const Node* part = node->as.parts.first; part != NULL; part = part->next) {
        bool is_type = part->type == NODE_STRUCT || part->type == NODE_ENUM;
        if (is_global && (is_type || part->type == NODE_DEF_VARIABLE || part->type == NODE_DEF_FUNCTION))
            collect_global(c, part);
        if (is_type) collect_type_name(c, part);
    }
    for (const TypeName* type_name = c->scope->type_names; type_name != NULL; type_name = type_name->next) {
        if (type_name->info != NULL) collect_fields(c, type_name);
        if (!is_global || type_name->node == NULL) continue;
        Variable* variable = find_declared(c->globals.variables, type_name->node);
        variable->type     = type_name->info != NULL ? type_name->info->itself : simple_type(TYPE_ERROR);
    }
    for (const Node* part = node->as.parts.first; part != NULL; part = part->next) {
        if (part->type == NODE_DEF_METHOD) collect_method(c, part);
        if (!is_global) continue;
        if (part->type == NODE_DEF_FUNCTION) {
            Function* function = new_function(c, part->as.value, &part->as.name, c->scope, NULL, NULL);
            find_declared(c->globals.variables, part)->function = function;
        } else if (part->type == NODE_DEF_VARIABLE && part->as.annotation != NULL) {
            find_declared(c->globals.variables, part)->type = written_type(c, part->as.annotation);
        }
    }
}

/* Reports that a block has no value although it needs one. `at` is the place, and `why` the reason. */
static void report_no_value(Checker* c, const Token* at, const Want* want, const char* why) {
    if (want->type != NULL && is_kind(want->type, TYPE_ERROR)) return;
    Text text = {.pool = &c->pool};
    if (want->type != NULL && want->wording == MUST_BE) {
        add_what(&text, want);
        add_text(&text, " must be %T%s", want->type, want->like != NULL ? want->like : "");
    } else {
        add_text(&text, "This block has to give a value");
    }
    add_text(&text, ", but %s", why);
    if (want->type != NULL) quiet(want->type);
    report_text(c, at->start, at->length, &text);
}

/*
 * Checks the statements of a block in the current scope. Returns the type of its
 * value, which is that of the last expression if no ';' ends it.
 */
static Type* statements(Checker* c, const Node* node, const Want* want) {
    bool        ends = false; /* before the end of the block, by a return */
    const Node* last = node->as.parts.last;
    Type*       type = simple_type(TYPE_NOTHING); /* of the last expression */
    collect(c, node);
    for (const Node* part = node->as.parts.first; part != NULL; part = part->next) {
        if (c->scope == &c->globals) c->statement = part;
        type = simple_type(TYPE_NOTHING);
        if (part->type != NODE_EXPRESSION_STATEMENT) {
            ends = statement(c, part) || ends;
            continue;
        }
        bool        gives_value = part == last && !part->as.has_semicolon;
        const Want* needed      = gives_value ? want : &DROP;
        const Node* value       = part->as.value;
        type = settled(value->type == NODE_BLOCK ? block(c, value, needed) : expression(c, value, needed));
        if (type->kind == TYPE_NEVER) ends = true;
        if (gives_value) return ends ? simple_type(TYPE_NEVER) : type;
    }
    if (ends) return simple_type(TYPE_NEVER);
    if (want->use != NEEDED) return simple_type(TYPE_NOTHING);

    if (type->kind == TYPE_ERROR) {
        if (want->type != NULL) quiet(want->type);
    } else if (is_value_type(type)) {
        report_no_value(c, &last->last, want, "the ';' here drops the value. Leave out the ';' to give it back");
    } else {
        report_no_value(c, &node->last, want, "the block ends here without one");
    }
    return simple_type(TYPE_ERROR);
}

/* A block in a scope of its own. */
static Type* block(Checker* c, const Node* node, const Want* want) {
    Scope* outer = c->scope;
    c->scope     = new_scope(c, outer);
    Type* type   = statements(c, node, want);
    c->scope     = outer;
    return type;
}

/* ── The program ── */

static void add_built_in(Checker* c, const char* name, BuiltIn built_in) {
    Token token         = {.type = TokenIdentifier, .start = name, .length = (int)strlen(name)};
    Type* type          = POOL_NEW(&c->pool, Type);
    type->kind          = TYPE_BUILT_IN;
    type->as.built_in   = built_in;
    add_variable(c, &c->built_ins, &token, type);
}

static int compare_calls(const void* left, const void* right) {
    const TopLevelCall* a = left;
    const TopLevelCall* b = right;
    if (a->end != b->end) return a->end < b->end ? -1 : 1;
    return a->node->start < b->node->start ? -1 : a->node->start > b->node->start;
}

/* The state of check_early_calls(). Each Code is in at most one of the lists. */
typedef struct {
    const TopLevelCall* call;
    Code*               pending; /* the call can run it, but what it calls is still to be looked at */
    Code*               waiting; /* it is further down, so only a later call can run it */
} Search;

/* Adds code to what a call runs. */
static void reach(Checker* c, Search* search, Code* code) {
    if (code->is_reached) return;
    code->is_reached = true;
    Code** list      = &search->pending;
    if (code->start >= search->call->end) {
        /* A function or struct would only be an undefined variable at this time. */
        Function* method = code->global_method;
        if (method == NULL) list = &search->waiting;
        else report_token(c, &method->name, "%N has to be defined before line %d, because the call there can already need it",
                          &method->name, search->call->node->line);
    }
    code->next_in_search = *list;
    *list                = code;
}

/*
 * Reports the top-level methods that a call further up can need. For each call in
 * top-level code, in their order, this goes through all code that it can run and
 * that no call before it could.
 */
static void check_early_calls(Checker* c) {
    if (c->call_count > 0) qsort(c->calls, (size_t)c->call_count, sizeof(TopLevelCall), compare_calls);
    Search search      = {0};
    bool   any_reached = false; /* whether a value was called, from when on any later one can be, too */
    for (int i = 0; i < c->call_count; i++) {
        const TopLevelCall* call = &c->calls[i];
        search.call   = call;
        Code* waiting = search.waiting;
        search.waiting = NULL;
        while (waiting != NULL) {
            Code* next          = waiting->next_in_search;
            waiting->is_reached = false;
            reach(c, &search, waiting);
            waiting = next;
        }

        bool calls_any = call->code == NULL;
        if (call->code != NULL) reach(c, &search, call->code);
        while (true) {
            if (calls_any && !any_reached) {
                any_reached = true;
                for (Code* value = c->values; value != NULL; value = value->next_value) reach(c, &search, value);
            }
            Code* code = search.pending;
            if (code == NULL) break;
            search.pending = code->next_in_search;
            calls_any      = code->calls_any || code->is_replaced;
            for (const CodeLink* link = code->calls; link != NULL; link = link->next) reach(c, &search, link->code);
        }
    }
}

/* Reports the empty lists and maps whose type nothing has settled. */
static void check_unknown(Checker* c) {
    if (c->skipped) return; /* the part that was skipped could have done it */
    for (Type* type = c->types.first_unknown; type != NULL; type = type->as.unknown.next) {
        if (type->as.unknown.settled != NULL || type->as.unknown.quiet) continue;
        const Node* node = type->as.unknown.node;
        if (node->type == NODE_LIST)
            report(c, node, "Nothing tells what this empty list holds. Write its type, as in def names: [string] = []");
        else
            report(c, node, "Nothing tells what this empty map holds. Write its type, as in def ages: {string: number} = {}");
    }
}

/* Adds what is known about a function in the message only now that its code is checked. */
static void complete_message(Checker* c, TypeError* error) {
    const Function* function = error->about;
    Type*           value    = function->last_value;
    bool            known    = value != NULL && is_value_type(value) && !has_gaps(value);
    Text            text     = {.pool = &c->pool};
    text_add_string(&text, error->message);
    if (!error->asks_for_result) {
        if (known) add_text(&text, ". Its last line gives %T, so add '-> %Y' after its parameters", value, value);
    } else if (value != NULL && is_kind(value, TYPE_NOTHING)) {
        add_text(&text, ". It gives nothing back, so put its code in { } and leave out the '='");
    } else if (known) {
        add_text(&text, ". Add '-> %Y' after its parameters", value);
    } else {
        add_text(&text, ". Add '->' and the type after its parameters");
    }
    error->message = text.chars;
}

static void complete_messages(Checker* c) {
    int count = 0;
    for (int i = 0; i < c->errors.count; i++) {
        TypeError error = c->errors.items[i];
        if (error.about != NULL) {
            /* That the function has no '->' was already reported where it returns the value. */
            if (error.about->returns_value && !error.asks_for_result) continue;
            complete_message(c, &error);
        }
        c->errors.items[count++] = error;
    }
    c->errors.count = count;
}

bool check_types(Heap* heap, const Node* program, const char* source) {
    Checker c       = {.heap = heap};
    c.types.pool    = &c.pool;
    c.globals.outer = &c.built_ins;
    c.scope         = &c.globals;
    pool_init(&c.pool, heap);
    add_built_in(&c, "print", BUILT_IN_PRINT);
    add_built_in(&c, "push",  BUILT_IN_PUSH);
    add_built_in(&c, "len",   BUILT_IN_LEN);
    add_built_in(&c, "has",   BUILT_IN_HAS);

    statements(&c, program, &DROP);
    check_unknown(&c);
    check_early_calls(&c);
    complete_messages(&c);
    bool correct = c.errors.count == 0;
    type_error_list_print(&c.errors, source);

    type_error_list_free(heap, &c.errors);
    FREE_ARRAY(heap, TopLevelCall, c.calls, c.call_capacity);
    pool_free(&c.pool);
    return correct;
}
