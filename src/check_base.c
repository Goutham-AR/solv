#include "check_parts.h"
#include <stdarg.h>
#include <string.h>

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

void add_text(Text* text, const char* format, ...) {
    va_list args;
    va_start(args, format);
    add_format(text, format, args);
    va_end(args);
}

TypeError* report_text(Checker* c, const char* start, int length, const Text* text) {
    type_error_list_add(c->heap, &c->errors, (TypeError){.start = start, .length = length, .message = text->chars});
    return &c->errors.items[c->errors.count - 1];
}

/* Reports a mistake in the code of a node. The result is valid until the next one. */
TypeError* report(Checker* c, const Node* node, const char* format, ...) {
    Text    text = {.pool = &c->pool};
    va_list args;
    va_start(args, format);
    add_format(&text, format, args);
    va_end(args);
    return report_text(c, node->start, node->length, &text);
}

TypeError* report_token(Checker* c, const Token* token, const char* format, ...) {
    Text    text = {.pool = &c->pool};
    va_list args;
    va_start(args, format);
    add_format(&text, format, args);
    va_end(args);
    return report_text(c, token->start, token->length, &text);
}

/* Reports a part of the program that this checker doesn't cover. */
Type* cannot_check(Checker* c, const Node* node, int length, const char* what) {
    Text text = {.pool = &c->pool};
    add_text(&text, "The checker can't check %s yet", what);
    report_text(c, node->start, length, &text);
    return simple_type(TYPE_ERROR);
}

/* Something whose type is needed now, but only depends on an empty list or map. */
Type* report_unknown(Checker* c, const Node* node, Type* type) {
    if (type->as.unknown.quiet) return simple_type(TYPE_ERROR);
    const Node* empty   = type->as.unknown.node;
    bool        is_list = empty->type == NODE_LIST;
    report(c, node, "The type of this isn't known yet, because nothing before it tells what the empty %s on line %d holds. "
                    "Write its type, as in %s",
           is_list ? "list" : "map", empty->line,
           is_list ? "def names: [string] = []" : "def ages: {string: number} = {}");
    quiet(type);
    return simple_type(TYPE_ERROR);
}

/* nil in a place whose type has to be found out. `name` is that of what needs a written type. */
Type* report_only_nil(Checker* c, const Node* node, const Token* name) {
    report(c, node, "%N needs a written type, because nil doesn't tell what else it can be, as in %N: number? = nil", name, name);
    return simple_type(TYPE_ERROR);
}

/* A value that would get out of the block with its enum, see leaves_block(). */
Type* report_leaving(Checker* c, const Node* node, const Type* type) {
    const Token* name = &type->as.declared.name;
    report(c, node, "No value of %N can get out of the block that %N is in, because each time the block runs, it makes a new %N",
           name, name, name);
    return simple_type(TYPE_ERROR);
}

const Node* without_brackets(const Node* node) {
    while (node->type == NODE_GROUPING) node = node->as.value;
    return node;
}

bool is_kind(Type* type, TypeKind kind) { return settled(type)->kind == kind; }

void add_what(Text* text, const Want* want) {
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

/* Something that can be nil as a condition: suggests how to check it. */
static void add_check(Text* text, const Node* node, Type* found, const Want* want) {
    node            = without_brackets(node);
    bool is_simple  = node->type == NODE_VARIABLE || node->type == NODE_CALL || node->type == NODE_INVOKE ||
                      node->type == NODE_GET_FIELD || node->type == NODE_GET_INDEX;
    bool is_short   = node->length <= 40 && memchr(node->start, '\n', (size_t)node->length) == NULL;
    bool is_bool    = without_nil(found)->kind == TYPE_BOOL;
    const char* end = is_bool ? (want->is_negated ? " == false" : " == true") : want->is_negated ? " == nil" : " != nil";
    if (want->before == NULL || settled(found)->kind != TYPE_OPTIONAL || !is_simple || !is_short) return;
    text_add_string(text, is_bool ? ". Write " : ". To check for nil, write ");
    text_add_string(text, want->before);
    text_add(text, node->start, node->length);
    text_add_string(text, end);
    text_add_string(text, want->after);
}

/* Reports a value that isn't of the type it must have. */
void report_mismatch(Checker* c, const Node* node, Type* found, const Want* want) {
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
    add_check(&text, node, found, want);
    if (want->wording == MUST_BE && is_kind(found, TYPE_NIL) && !has_gaps(want->type))
        add_text(&text, ". Only a type with '?' can hold nil, as in %Y", optional_type(&c->types, want->type));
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

/* ── nil ── */

/* Why checking a value for nil in front of this may not help, or not be enough. */
static void add_advice(const Checker* c, Text* text, const Node* node) {
    node = without_brackets(node);
    if (node->type != NODE_VARIABLE) {
        text_add_string(text, ". A check only counts for a variable, so copy this to one first, or use match");
        return;
    }
    const Token*    name     = &node->as.name;
    const Variable* variable = find_variable(c, name);
    const Tracked*  tracked  = variable != NULL ? variable->tracked : NULL;
    if (tracked == NULL) return;
    if (tracked->changed_elsewhere)
        add_text(text, ". A function can change %N at any time, so copy it to another variable first and check that", name);
    else if (tracked->not_nil_in != NULL)
        add_text(text, ". A check outside of this function doesn't count, because it can run at another time");
    else if (tracked->loop != NULL && node->start > tracked->loop->start &&
             node->start < tracked->loop->start + tracked->loop->length)
        add_text(text, ". A check before the loop doesn't count, because the loop gives %N a new value", name);
    else if (c->jumped_to != NULL)
        add_text(text, ". No check before this line counts, because %N is used further up. Write the type of %N to change that",
                 c->jumped_to, c->jumped_to);
}

/*
 * For a value that must not be nil in this place. `use` says what the program does
 * with it, and can have a %N for `name`. Returns its type, or an error after reporting one.
 */
Type* never_nil(Checker* c, const Node* node, Type* type, const char* use, const Token* name) {
    type = settled(type);
    if (type->kind != TYPE_OPTIONAL) return type;
    Text text = {.pool = &c->pool};
    add_text(&text, "This can be nil, so check that before ");
    add_text(&text, use, name);
    add_advice(c, &text, node);
    report_text(c, node->start, node->length, &text);
    return simple_type(TYPE_ERROR);
}

/* A value that would be of the right type if it couldn't be nil. */
static void report_can_be_nil(Checker* c, const Node* node, Type* found, const Want* want) {
    if (want->wording != MUST_BE) {
        never_nil(c, node, found, "using '%N'", want->name);
        return;
    }
    Text text = {.pool = &c->pool};
    add_what(&text, want);
    add_text(&text, " must be %T%s, but this can be nil, so check that first", want->type,
             want->like != NULL ? want->like : "");
    add_advice(c, &text, node);
    report_text(c, node->start, node->length, &text);
}

/* The 'T?' that the variable in `node` was declared with, or NULL. It can be known not to be nil here. */
Type* declared_optional(const Checker* c, const Node* node) {
    node = without_brackets(node);
    if (node->type != NODE_VARIABLE) return NULL;
    const Variable* variable = find_variable(c, &node->as.name);
    if (variable == NULL || variable->ambiguous || variable->type == NULL) return NULL;
    Type* type = settled(variable->type);
    return type->kind == TYPE_OPTIONAL ? type : NULL;
}

bool could_be_nil(const Checker* c, const Node* node, Type* type) {
    return is_kind(type, TYPE_OPTIONAL) || is_kind(type, TYPE_NIL) || declared_optional(c, node) != NULL;
}

/*
 * The type of something that is either of type `type` or, with `can_be_nil`, nil. The
 * first is NEVER if it is always nil.
 */
Type* or_nil(Checker* c, const Node* node, Type* type, bool can_be_nil) {
    type = settled(type);
    if (!can_be_nil || type->kind == TYPE_OPTIONAL || type->kind == TYPE_ERROR || type->kind == TYPE_NOTHING) return type;
    if (type->kind == TYPE_NEVER)   return simple_type(TYPE_NIL);
    if (type->kind == TYPE_UNKNOWN) return report_unknown(c, node, type);
    return optional_type(&c->types, type);
}

/* ── Values in their place ── */

/* Checks what an expression gives against what its place needs. Returns an error type after reporting one. */
Type* finish(Checker* c, const Node* node, Type* type, const Want* want) {
    type = settled(type);
    if (want->use == DROPPED) return type;
    switch (type->kind) {
    case TYPE_STRUCT_ITSELF: {
        const Token* name = &type->as.declared.name;
        report(c, node, "%N is the struct itself and not a value. It can only create one, as in %N { ... }, "
                        "or call a function, as in %N.name()", name, name, name);
        return simple_type(TYPE_ERROR);
    }
    case TYPE_ENUM_ITSELF: {
        const Token* name = &type->as.declared.name;
        report(c, node, "%N is the enum itself and not a value. Its values are its variants, which come after a '.'", name);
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
    if (want->is_left_of_or && (type->kind == TYPE_OPTIONAL || declared_optional(c, node) != NULL)) return type;

    switch (want->exact ? fit(want->type, type) : fit_value(want->type, type, want->or_nil)) {
    case FITS:
        return type;
    case FITS_NOT:
        if (type->kind == TYPE_OPTIONAL && !want->exact && want->before == NULL && fit(want->type, without_nil(type)) == FITS)
            report_can_be_nil(c, node, type, want);
        else
            report_mismatch(c, node, type, want);
        break;
    case FITS_NOT_BY_NIL: {
        const Node* empty = settled(want->type)->as.unknown.node;
        report(c, node, "Nothing before this tells what the empty %s on line %d can hold besides nil. Write its type, as in %s",
               empty->type == NODE_LIST ? "list" : "map", empty->line,
               empty->type == NODE_LIST ? "def names: [string?] = []" : "def ages: {string: number?} = {}");
        quiet(want->type);
        break;
    }
    case FITS_NOT_OUTSIDE: {
        Type* leaving = leaves_block(type, 0);
        report_leaving(c, node, leaving != NULL ? leaving : leaves_block(want->type, 0));
        quiet(want->type);
        quiet(type);
        break;
    }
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

/* Whether nothing more can be said about the type, because of a mistake or because no value gets here. */
bool is_lost(Type* type) { return is_kind(type, TYPE_ERROR) || is_kind(type, TYPE_NEVER); }

/* The type for something that keeps a value of type `type`. */
Type* kept(Type* type) { return is_lost(type) ? simple_type(TYPE_ERROR) : type; }

/* ── Scopes ── */

Scope* new_scope(Checker* c, Scope* outer) {
    Scope* scope      = POOL_NEW(&c->pool, Scope);
    scope->outer      = outer;
    scope->context    = c->context;
    scope->level      = outer->level + 1;
    scope->enum_level = outer->enum_level;
    return scope;
}

Variable* add_variable(Checker* c, Scope* scope, const Token* name, Type* type) {
    Variable* variable = POOL_NEW(&c->pool, Variable);
    variable->name     = *name;
    variable->type     = type;
    variable->tracked  = flow_find(&c->flow, name);
    variable->next     = scope->variables;
    scope->variables   = variable;
    return variable;
}

Variable* find_in_scope(const Scope* scope, const Token* name) {
    for (Variable* variable = scope->variables; variable != NULL; variable = variable->next) {
        if (identifiers_equal(&variable->name, name)) return variable;
    }
    return NULL;
}

Variable* find_variable(const Checker* c, const Token* name) {
    for (const Scope* scope = c->scope; scope != NULL; scope = scope->outer) {
        Variable* variable = find_in_scope(scope, name);
        if (variable != NULL) return variable;
    }
    return NULL;
}

TypeName* find_type_name_in(const Scope* scope, const Token* name) {
    for (TypeName* type_name = scope->type_names; type_name != NULL; type_name = type_name->next) {
        if (identifiers_equal(&type_name->name, name)) return type_name;
    }
    return NULL;
}

TypeName* find_type_name(const Checker* c, const Token* name) {
    for (const Scope* scope = c->scope; scope != NULL; scope = scope->outer) {
        TypeName* type_name = find_type_name_in(scope, name);
        if (type_name != NULL) return type_name;
    }
    return NULL;
}

/* Finds what a block around this point defines under a name, although only further down. */
const Node* find_further_down(const Checker* c, const Token* name) {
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
void has_effect(Checker* c, const Node* node) {
    for (Scope* scope = c->scope; scope != NULL && scope->context == c->context; scope = scope->outer)
        scope->last_effect = node;
}

/* Tells that `node` calls a function or creates a struct with its defaults. `code` is NULL if it isn't known. */
void calls_code(Checker* c, const Node* node, Code* code) {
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
void becomes_value(Checker* c, Code* code) {
    if (code->is_value) return;
    code->is_value   = true;
    code->next_value = c->values;
    c->values        = code;
}

/* ── Written types ── */

static bool is_name(const Token* token, const char* name) {
    return token->length == (int)strlen(name) && memcmp(token->start, name, (size_t)token->length) == 0;
}

/* Returns the type that is always there under a name, or NULL if there is none. */
Type* built_in_type(const Token* name) {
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

Type* written_type(Checker* c, const Node* node) {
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
    case NODE_OPTIONAL_TYPE: {
        Type* type = written_type(c, node->as.value); /* which has no '?', or that would be a syntax error */
        return is_lost(type) ? type : optional_type(&c->types, type);
    }
    default:
        return simple_type(TYPE_ERROR);
    }
}

/* Adds the names in '<' and '>' to a scope. They fit everywhere, because they can't be checked yet. */
void add_type_parameters(Checker* c, Scope* scope, const NodeList* list) {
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
