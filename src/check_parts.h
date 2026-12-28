#ifndef SOLV_CHECK_PARTS_H
#define SOLV_CHECK_PARTS_H

#include "common.h"
#include "ast.h"
#include "cases.h"
#include "checker.h"
#include "flow.h"
#include "heap.h"
#include "type_errors.h"
#include "types.h"

/*
 * What the files of the checker share: checker.c, which is where to start, and all
 * check_*.c. Comments on the functions are where they are defined.
 */

/* How deep in the tree the checker can be to still jump somewhere else, see NESTING_MAX in parser.c. */
#define JUMP_DEPTH_MAX 500

typedef struct Scope         Scope;
typedef struct TypeInfo      TypeInfo;
typedef struct CheckedModule CheckedModule;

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
    int              reached_in;    /* the last program whose calls can run it, see Checker.program */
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
    struct TypeInfo* info;        /* that of the struct or enum of a method, or NULL */
    int              position;    /* of a method in TypeInfo.methods, from the first one that was defined */
    Progress         progress;
    Type*            last_value;  /* what its last line gives, or NULL, if no written type says so */
    bool             returns_value; /* although it has no '->', which has been reported */
    bool             must_give_nothing; /* because of where it is used */
    Code             code;
    struct Function* next;        /* in Scope.methods */
    struct Function* next_method; /* in TypeInfo.methods */
} Function;

typedef struct {
    Token       name;
    const Node* node;
    Type*       type; /* NULL as long as the default isn't checked and no type is written */
    Progress    progress; /* of its default */
} Field;

/* What is known about a struct or an enum. An enum has no fields. */
struct TypeInfo {
    Token       name;
    const Node* node;
    Type*       type;   /* of its values */
    Type*       itself;
    Scope*      scope;  /* has only its type parameters */
    Field*      fields;
    int         field_count;
    Function*   methods;           /* the last one first */
    int         method_count;
    const Node* last_effect;       /* that of its scope when it was declared */
    Code        defaults;
    bool        defaults_checked;
    Naming      naming;
    CheckedModule* module;   /* the file it is from, see Checker.module */
    bool        is_in_block; /* not at the top level, so other files can't name it */
    int         extended_in; /* the last program with a method for it that came after the one with itself */
};

/* A name that can stand in an expression. */
typedef struct Variable {
    Token            name;
    const Node*      node;      /* its declaration, at the top level */
    Type*            type;      /* NULL if it is a top-level one that wasn't reached yet and has no written type */
    Function*        function;  /* or NULL. Its result may still have to be worked out. */
    Progress         progress;
    bool             ambiguous; /* defined more than once */
    const Node*      use;       /* the USE that it comes from, or NULL */
    const CheckedModule* from;  /* what that has taken it out of, or NULL */
    Tracked*         tracked;   /* NULL if it is built in or from another file */
    struct Variable* next;
} Variable;

/* A name that can stand in a type. */
typedef struct TypeName {
    Token            name;
    Type*            type;
    /* These are NULL if it is a type parameter. */
    const Node*      node;
    TypeInfo*        info;
    Scope*           scope; /* has only its type parameters */
    struct TypeName* next;
} TypeName;

/* A type that takes the place of a type parameter, see check_keys(). */
typedef struct KeyCheck {
    Type*            parameter;
    Type*            type;
    const Node*      node;
    struct KeyCheck* next;
    struct KeyCheck* previous;
} KeyCheck;

/* The function whose code is being checked, or the default of a field. NULL for top-level code. */
typedef struct {
    Function* function; /* NULL for a default */
    bool      finds_result; /* because it has '=' and no written result */
    Type*     result;    /* then: what the first `return` gives, without nil, or NULL */
    bool      returns_nil; /* and whether one can give nil */
    Code*     code;
    Body      body;
} Context;

struct Scope {
    Scope*      outer;
    Context*    context;
    const Node* block;     /* whose statements are in it, or NULL */
    Variable*   variables; /* the last one first */
    TypeName*   type_names;
    Function*   methods;   /* those declared in it, of any struct */
    const Node* last_effect; /* the last code directly in it that can take a value out of it, or NULL */
    int         level;       /* how many scopes are around it, 0 for the top level */
    Type**      parameters;  /* its type parameters */
    int         parameter_count;
    int         enum_level;  /* that of the innermost block with an enum or function with type parameters around this point, see leaves_block() */
};

/* A file that others use, after it was checked. */
struct CheckedModule {
    int            number;
    ModuleName     name;
    Scope          scope;  /* its top level */
    Type           itself; /* that of its name */
    CheckedModule* next;
};

/* A loop whose block is being checked. */
typedef struct {
    int     mark;   /* where the flow was when the condition was checked */
    Outcome breaks; /* what all of its breaks so far have in common. Not reached if there is none. */
} Loop;

struct Checker {
    Heap*         heap;
    Pool          pool;
    TypeMaker     types;
    TypeErrorList errors;
    Scope         built_ins;
    Scope         globals;   /* of the program that is checked now */
    Scope         outside;   /* that of the main file or the REPL, while a module is checked */
    bool          is_repl;
    CheckedModule* modules;  /* the last one first */
    CheckedModule* module;   /* the one that is checked now, or NULL if that is the main file or a line in the REPL */
    Scope*        scope;
    Context*      context;
    Flow          flow;
    Loop*         loop;      /* the innermost one whose block is checked now, or NULL */
    const Token*  jumped_to; /* the top-level variable whose value is checked before its line, or NULL */
    const Node*   statement; /* the top-level one */
    int           depth;     /* how many expressions are around this one */
    Function*     called;    /* by the last call that gave nothing back, NULL if it isn't known */
    const Token*  called_name; /* or NULL */
    Code*         values;    /* the functions that are used as values */
    KeyCheck*     first_key_check;
    KeyCheck*     last_key_check;
    TopLevelCall* calls;
    int           call_count;
    int           call_capacity;
    int           program;    /* the number of the one that is checked now, from 1 */
    const char*   source;     /* its text */
    const char*   source_end;
    TypeName*     earlier_types; /* the first one in `globals` that is from an earlier program */
    const Reporter* reporter;    /* where the mistakes go, or NULL for stderr */
    struct Index*   index;       /* or NULL, see note() */
};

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
    bool         or_nil;  /* nil will do, too */
    bool         exact;   /* the types must be the same, although a T is allowed in place of a T? elsewhere */
    bool         is_left_of_or; /* something that can be nil will do, too */
    bool         or_any;  /* an any will do, too */
    bool         is_hint; /* the type is only a guess, which nothing has to follow */
    Wording      wording;
    const char*  what;    /* for messages, a format for `name` and `position` */
    const Token* name;    /* with RULE and COMPARE that of the operator */
    int          position;
    const char*  like;    /* goes after the type, or NULL */
    /* For a condition: what is around it in a suggestion to check for nil. The first is NULL for all others. */
    const char*  before;
    const char*  after;
    bool         is_negated; /* it comes after a '!' */
    /*
     * A function that gives nothing back will do where one that gives back a T is needed, which
     * T then is nil. Only for the arguments of functions in C, see std.tasks.
     */
    bool         nothing_as_nil;
} Want;

static const Want DROP       = {.use = DROPPED};
static const Want ANY_RESULT = {.use = EITHER};
static const Want ANY_VALUE  = {.use = NEEDED};

/* For a value that goes with a mistake that was already reported, so that its own type can't be wrong. */
static inline Want anything(void) { return (Want){.use = NEEDED, .type = simple_type(TYPE_ERROR)}; }

/* A type for one use of something with type parameters, and what these stand for there. */
typedef struct {
    Type*  type;
    Type** unknowns; /* those that are new */
    int    count;
} Made;

/* What a call, struct or variant gets for one of its parts. */
typedef struct {
    const Node* node;
    Want        want;
    Type*       found;   /* its type, if that has to be compared later, or NULL */
    bool        is_left; /* it still has to be checked */
} Argument;

/* What is known about variables after a condition, for each of its results. */
typedef struct {
    Outcome yes;
    Outcome no;
} Ways;

/* The sides of an `if` or the arms of a `match`, of which only one runs. */
typedef struct {
    Want        next;       /* what the next one must be */
    const char* each;       /* for messages about one that isn't like the first */
    const char* no_value;   /* the same if the first gave nothing back */
    Type*       type;       /* what those so far give, without nil. NEVER if there was none that gives something. */
    bool        can_be_nil;
    bool        is_wrong;   /* one of them has a mistake */
    int         start;      /* what was known before them */
    Outcome     after;      /* what is known after them */
} Sides;

/* ── check_base.c: Messages, values in their place, names and written types ── */

void add_text(Text* text, const char* format, ...);
TypeError* report_text(Checker* c, const char* start, int length, const Text* text);
TypeError* report(Checker* c, const Node* node, const char* format, ...);
TypeError* report_token(Checker* c, const Token* token, const char* format, ...);
Type* cannot_check(Checker* c, const Node* node);
Type* report_only_nil(Checker* c, const Node* node, const Token* name);
Type* report_leaving(Checker* c, const Node* node, const Type* type);
const Node* without_brackets(const Node* node);
void add_what(Text* text, const Want* want);
void report_mismatch(Checker* c, const Node* node, Type* found, const Want* want);
Type* never_nil(Checker* c, const Node* node, Type* type, const char* use, const Token* name);
Type* declared_optional(const Checker* c, const Node* node);
bool could_be_nil(const Checker* c, const Node* node, Type* type);
Type* or_nil(Checker* c, Type* type, bool can_be_nil);
Type* finish(Checker* c, const Node* node, Type* type, const Want* want);
bool is_lost(Type* type);
Type* kept(Type* type);
Scope* new_scope(Checker* c, Scope* outer);
Variable* add_variable(Checker* c, Scope* scope, const Token* name, Type* type);
Variable* find_in_scope(const Scope* scope, const Token* name);
Variable* find_variable(const Checker* c, const Token* name);
TypeName* find_type_name_in(const Scope* scope, const Token* name);
TypeName* find_type_name(const Checker* c, const Token* name);
bool in_this_program(const Checker* c, const char* place);
const char* where_defined(Checker* c, const Token* name);
const Node* find_further_down(const Checker* c, const Token* name);
void has_effect(Checker* c, const Node* node);
void calls_code(Checker* c, const Node* node, Code* code);
void becomes_value(Checker* c, Code* code);
Type* built_in_type(const Token* name);
Type* written_type(Checker* c, const Node* node);

/* ── check_modules.c: What other files define ── */

void show_names(Checker* c, bool is_shown);
const Token* shown(Checker* c, const TypeInfo* info);
Variable* find_in_module(Checker* c, const CheckedModule* module, const Token* name);
bool can_use_method(Checker* c, const Function* method, const Token* name);
TypeInfo* type_in_module(Checker* c, const Token* module_name, const Token* name);
void report_outside(Checker* c, const Token* name, const Variable* variable, const CheckedModule* from);
Variable* add_global(Checker* c, const Token* name, const Node* node);
void add_used(Checker* c, const Node* program);
void enter_module(Checker* c, const Program* program);
void leave_module(Checker* c);
void check_pub(Checker* c, const Node* program);

/* ── check_generics.c: Type parameters and unknown types ── */

void add_type_parameters(Checker* c, Scope* scope, const Token* owner, const NodeList* list, bool of_function);
void check_parameter_names(Checker* c, const Scope* scope);
void check_type_name(Checker* c, const TypeName* type_name);
void check_used_in_function(Checker* c, const Function* function);
void check_used_in_type(Checker* c, const TypeInfo* info);
void check_keys(Checker* c);
void extend_earlier(Checker* c, TypeInfo* info);
void check_extended(Checker* c);
Type* with_written_types(Checker* c, const Node* node, const TypeInfo* info, Type** arguments);
Made make_value(Checker* c, const Node* node, const TypeInfo* info);
Made use_function(Checker* c, const Node* node, const Function* function, Type* receiver);
Type* part_of_value(Checker* c, Type* of, const TypeInfo* info, Type* type);
void check_arguments(Checker* c, const Made* made, Argument* arguments, int count, const Want* want);
Type* report_unknown(Checker* c, const Node* node, Type* type);
void report_nil_for_unknown(Checker* c, const Node* node, Type* type);
void check_unknown(Checker* c);

/* ── check_functions.c: Functions, calls and variables ── */

Function* prepare_function(Checker* c, const Node* node, const Token* name, Scope* outer, TypeInfo* info, Type* self, Type* known);
void check_function(Checker* c, Function* function);
Type* type_of_function(Checker* c, Function* function);
Type* function_value(Checker* c, const Node* node, const Want* want);
/* `type`, of a function that gives nothing back, as one that gives nil, where `want` allows that. */
Type* nothing_as_nil(Checker* c, Type* type, const Want* want);
void return_statement(Checker* c, const Node* node);
Type* call_value(Checker* c, const Node* node, Type* left, const Want* want);
Type* invoke_method(Checker* c, const Node* node, Type* left, const Want* want);
void check_global(Checker* c, Variable* variable, bool is_jump);
Type* type_of_variable(Checker* c, Variable* variable);
Variable* existing_variable(Checker* c, const Token* name);
bool can_be_nil(Type* value);
bool is_not_nil(Type* value);
Type* value_of_variable(Checker* c, const Node* node, Variable* variable);
Type* variable_use(Checker* c, const Node* node);
Type* assign(Checker* c, const Node* node);

/* ── check_types.c: Structs and enums ── */

Field* find_field(const TypeInfo* info, const Token* name);
Function* find_method(const TypeInfo* info, const Token* name);
Place place_of_method(const Function* method);
void check_default(Checker* c, TypeInfo* info, Field* field);
Made use_method(Checker* c, const Node* node, Function* method, Type* receiver);
bool is_enum(const TypeInfo* info);
void add_variant(Text* text, const TypeInfo* info, const Variant* variant);
Type* variant_value(Checker* c, const Node* node, const TypeInfo* info, const Variant* variant, const Want* want);
Type* get_field(Checker* c, const Node* node, Type* left, const Want* want);
Type* type_after(Type* type, Type* value);
Type* set_field(Checker* c, const Node* node, Type* left);
Type* struct_value(Checker* c, const Node* node, Type* left, const Want* want);

/* ── check_values.c: Lists, maps, operators, conditions and if ── */

Type* list_value(Checker* c, const Node* node, const Want* want);
Type* map_value(Checker* c, const Node* node, const Want* want);
Type* index_value(Checker* c, const Node* node, Type* left);
Type* set_index(Checker* c, const Node* node, Type* left);
Ways condition(Checker* c, const Node* node, const char* what, const char* before, const char* after);
void goes_on(Checker* c, Outcome* result, Outcome* other);
Type* binary_operator(Checker* c, const Node* node, Type* left);
Type* negative(Checker* c, const Node* node);
Type* either_way(Checker* c, const Node* node);
const Node* end_of_block(const Node* code);
Sides new_sides(Checker* c, const Want* want);
void check_side(Checker* c, Sides* sides, const Node* code);
Type* finish_sides(Checker* c, const Node* node, Sides* sides, const Want* want);
Type* if_expression(Checker* c, const Node* node, const Want* want);

/* ── check_match.c: match ── */

Type* match_expression(Checker* c, const Node* node, const Want* want);

/* ── index.c: What the language server learns, see index.h ── */

typedef enum {
    NOTE_VARIABLE,       /* `target` is the Variable that the name stands for, or NULL */
    NOTE_DEFINITION,     /* `target` is the Variable that the name defines */
    NOTE_TYPE_MODULE,    /* the Variable of the module before a '.' in a written type, or NULL */
    NOTE_TYPE,           /* the TypeName in a written type, or NULL */
    NOTE_INFO,           /* the TypeInfo of a struct or enum that the name defines */
    NOTE_FIELD,          /* a Field */
    NOTE_METHOD,         /* a Function */
    NOTE_VARIANT,        /* a Variant */
    NOTE_MEMBER,         /* the name after a '.', and `left` the type of what is before it */
    NOTE_TYPE_MEMBER,    /* the same in a written type, where only a module can be before it */
    NOTE_PATTERN_MEMBER, /* the same in a pattern, where only an enum can be before it */
} NoteKind;

void index_note(struct Index* index, Checker* c, const Token* name, NoteKind kind, const void* target, Type* left);

/* Tells the index of the language server about a name, if there is one. Nothing else changes. */
static inline void note(Checker* c, const Token* name, NoteKind kind, const void* target, Type* left) {
    if (c->index != NULL) index_note(c->index, c, name, kind, target, left);
}

/* ── checker.c: Expressions, statements and blocks ── */

void replace_earlier(Checker* c, const Token* name);
Type* expression(Checker* c, const Node* node, const Want* want);
Type* variable_value(Checker* c, const Node* node, Type* written);
Type* statements(Checker* c, const Node* node, const Want* want);
Type* block(Checker* c, const Node* node, const Want* want);

#endif /* SOLV_CHECK_PARTS_H */
