#include "check_parts.h"
#include <string.h>

/*
 * Type parameters. Inside of its own code, a T is a type like any other, of which only
 * nothing is known. Outside, each use of a function, struct or enum gets a new unknown
 * type for each of its type parameters, which then settles like that of an empty list.
 */

/* ── Their names ── */

/* Adds the names in '<' and '>' to a scope. `owner` is the name of what has them. */
void add_type_parameters(Checker* c, Scope* scope, const Token* owner, const NodeList* list, bool of_function) {
    int i                  = 0;
    scope->parameters      = POOL_ARRAY(&c->pool, Type*, list->count);
    scope->parameter_count = list->count;
    for (const Node* node = list->first; node != NULL; node = node->next) {
        Type* type                     = POOL_NEW(&c->pool, Type);
        type->kind                     = TYPE_PARAMETER;
        type->as.parameter.name        = node->as.name;
        type->as.parameter.owner       = *owner;
        type->as.parameter.scope       = scope;
        type->as.parameter.level       = scope->level;
        type->as.parameter.of_function = of_function;
        scope->parameters[i++]         = type;

        TypeName* type_name = POOL_NEW(&c->pool, TypeName);
        type_name->name     = node->as.name;
        type_name->type     = type;
        type_name->next     = scope->type_names;
        scope->type_names   = type_name;
        note(c, &node->as.name, NOTE_TYPE, type_name, NULL);
    }
}

/* Finds what else a name means in the scopes from `scope` on, without `self`. */
static const TypeName* other_type_name(const Scope* scope, const Token* name, const TypeName* self) {
    for (; scope != NULL; scope = scope->outer) {
        for (const TypeName* other = scope->type_names; other != NULL; other = other->next) {
            if (other != self && identifiers_equal(&other->name, name)) return other;
        }
    }
    return NULL;
}

/* Reports type parameters with the name of another type. All types around them must have been collected. */
void check_parameter_names(Checker* c, const Scope* scope) {
    for (int i = 0; i < scope->parameter_count; i++) {
        const Token*    name  = &scope->parameters[i]->as.parameter.name;
        const TypeName* other = other_type_name(scope->outer, name, NULL);
        if (built_in_type(name) == NULL && other == NULL) continue;
        scope->parameters[i]->as.parameter.is_used = true; /* one mistake is enough */
        if (built_in_type(name) != NULL)
            report_token(c, name, "%N is a built-in type, so this type parameter needs another name", name);
        else if (other->info != NULL)
            report_token(c, name, "%N is already %s %s, so this type parameter needs another name", name,
                         is_enum(other->info) ? "an enum" : "a struct", where_defined(c, &other->name));
        else
            report_token(c, name, "%N is already a type parameter of %N, so this one needs another name", name,
                         &other->type->as.parameter.owner);
    }
}

/* Reports a struct or enum with the name of a type parameter around it. */
void check_type_name(Checker* c, const TypeName* type_name) {
    const Token*    name  = &type_name->name;
    const TypeName* other = other_type_name(c->scope, name, type_name);
    if (other != NULL && other->info == NULL)
        report_token(c, name, "%N is already a type parameter of %N, so this needs another name", name,
                     &other->type->as.parameter.owner);
}

/*
 * Reports the type parameters of a function that none of its calls could settle. This
 * comes after its parameters and again after its code, if that tells the result.
 */
void check_used_in_function(Checker* c, const Function* function) {
    Type* result = function->type->as.function.result;
    for (int i = 0; i < function->scope->parameter_count; i++) {
        Type*        parameter = function->scope->parameters[i];
        const Token* name      = &parameter->as.parameter.name;
        if (function->progress == NOT_STARTED) parameter->as.parameter.in_signature = parameter->as.parameter.is_used;
        if (parameter->as.parameter.in_signature || result == NULL || is_kind(result, TYPE_ERROR) || has_part(result, parameter)) continue;
        report_token(c, name, "%N is never used in the parameters or the result of %N, so no call could tell what it is. Leave it out",
                     name, &function->name);
    }
}

/* The same for a struct or enum, after everything that belongs to it. */
void check_used_in_type(Checker* c, const TypeInfo* info) {
    if (info->node->as.has_semicolon) return; /* it has no fields that could use them, see struct_declaration() in parser.c */
    for (int i = 0; i < info->scope->parameter_count; i++) {
        const Type*  parameter = info->scope->parameters[i];
        const Token* name      = &parameter->as.parameter.name;
        if (!parameter->as.parameter.is_used) report_token(c, name, "%N is never used in %N. Leave it out", name, &info->name);
    }
}

/* ── Keys of maps ── */

static void report_key(Checker* c, const Node* node, const Type* parameter, Type* type) {
    report(c, node, "%N of %N is used for the keys of a map, so it must be a string, a number or a bool, and not %T",
           &parameter->as.parameter.name, &parameter->as.parameter.owner, type);
}

/*
 * Tells that `type` takes the place of a type parameter. If that is used for the keys
 * of a map, which can turn out later, it must be a type for these. `node` is where.
 * Returns the type, or an error after reporting one.
 */
static Type* stands_for(Checker* c, const Node* node, Type* parameter, Type* type) {
    if (parameter->as.parameter.is_key && !fits_as_key(type)) {
        report_key(c, node, parameter, type);
        return simple_type(TYPE_ERROR);
    }
    KeyCheck* check  = POOL_NEW(&c->pool, KeyCheck);
    check->parameter = parameter;
    check->type      = type;
    check->node      = node;
    check->previous  = c->last_key_check;
    if (c->last_key_check != NULL) c->last_key_check->next = check;
    else                           c->first_key_check = check;
    c->last_key_check = check;
    return type;
}

/* Passes on that a type parameter is a key. Returns whether that was new for another one. */
static bool pass_on(const KeyCheck* check) {
    Type* type = settled(check->type);
    if (!check->parameter->as.parameter.is_key || type->kind != TYPE_PARAMETER || type->as.parameter.is_key) return false;
    type->as.parameter.is_key = true;
    return true;
}

/* Reports the types that something uses as keys through a type parameter. */
void check_keys(Checker* c) {
    /* In both directions, or a long row of functions that call each other would take a long time. */
    for (bool changed = true; changed;) {
        changed = false;
        for (KeyCheck* check = c->first_key_check; check != NULL; check = check->next)    changed = pass_on(check) || changed;
        for (KeyCheck* check = c->last_key_check; check != NULL; check = check->previous) changed = pass_on(check) || changed;
    }
    for (KeyCheck* check = c->first_key_check; check != NULL; check = check->next) {
        const Type* parameter = check->parameter;
        if (!parameter->as.parameter.is_key || fits_as_key(check->type)) continue;
        report_key(c, check->node, parameter, check->type);
    }
}

/*
 * Tells that this program has a method for a struct or enum of an earlier one. Values of
 * that exist already, so the method can't ask for more of its type parameters.
 */
void extend_earlier(Checker* c, TypeInfo* info) {
    if (info->extended_in == c->program) return; /* or a method before this one could have marked them already */
    info->extended_in = c->program;
    for (int i = 0; i < info->scope->parameter_count; i++)
        info->scope->parameters[i]->as.parameter.was_key = info->scope->parameters[i]->as.parameter.is_key;
}

/* Reports the methods that do. */
void check_extended(Checker* c) {
    for (const Function* method = c->globals.methods; method != NULL; method = method->next) {
        if (!in_this_program(c, method->name.start)) break;
        const TypeInfo* info = method->info;
        if (info == NULL || info->extended_in != c->program) continue;
        for (int i = 0; i < info->scope->parameter_count; i++) {
            Type*        parameter = info->scope->parameters[i];
            const Token* name      = &parameter->as.parameter.name;
            if (!parameter->as.parameter.is_key || parameter->as.parameter.was_key) continue;
            report_token(c, &method->name, "This uses %N for the keys of a map, but values of %N can already exist with any type for it. "
                                           "Define %N again, together with this method", name, &info->name, &info->name);
            parameter->as.parameter.was_key = true; /* one message is enough */
        }
    }
}

/* ── New types for each use ── */

/* The struct or enum with the types written in '<' and '>', of which there is the right number. */
Type* with_written_types(Checker* c, const Node* node, const TypeInfo* info, Type** arguments) {
    const Node* part = node->as.parts.first;
    for (int i = 0; i < info->scope->parameter_count; i++, part = part->next)
        arguments[i] = stands_for(c, part, info->scope->parameters[i], arguments[i]);
    return info->scope->parameter_count == 0 ? info->type : with_arguments(&c->types, info->type, arguments);
}

/* Makes an unknown type for each type parameter of `scope` and adds it to `made`. */
static Type** new_unknowns(Checker* c, const Node* node, const Scope* scope, Made* made) {
    Type** arguments = &made->unknowns[made->count];
    for (int i = 0; i < scope->parameter_count; i++) {
        Type* type                 = unknown_type(&c->types, node, c->scope->level);
        type->as.unknown.parameter = scope->parameters[i];
        arguments[i]               = type;
        stands_for(c, node, scope->parameters[i], type);
    }
    made->count += scope->parameter_count;
    return arguments;
}

static void tell_whole(Made* made, Type* whole) {
    for (int i = 0; i < made->count; i++) made->unknowns[i]->as.unknown.whole = whole;
}

/* The type of a new value of a struct or enum. */
Made make_value(Checker* c, const Node* node, const TypeInfo* info) {
    const Scope* scope = info->scope;
    Made         made  = {.type = info->type, .unknowns = POOL_ARRAY(&c->pool, Type*, scope->parameter_count)};
    if (scope->parameter_count == 0) return made;
    made.type = with_arguments(&c->types, info->type, new_unknowns(c, node, scope, &made));
    tell_whole(&made, made.type);
    return made;
}

/*
 * The type of a function for one use of it. `receiver` is the type of the value that a
 * method is called on, or NULL. The function's type must be known.
 */
Made use_function(Checker* c, const Node* node, const Function* function, Type* receiver) {
    const Scope*    own  = function->scope;
    const TypeInfo* info = function->info;
    Made            made = {.type = function->type};
    int             all  = own->parameter_count + (info != NULL ? info->scope->parameter_count : 0);
    if (all == 0) return made;
    made.unknowns = POOL_ARRAY(&c->pool, Type*, all);

    /*
     * All are replaced at once. Where a method calls itself, the types of the receiver
     * can have the method's own parameters in them, which must stay as they are.
     */
    Type** parameters = POOL_ARRAY(&c->pool, Type*, all);
    Type** arguments  = POOL_ARRAY(&c->pool, Type*, all);
    int    count      = 0;
    if (info != NULL && info->scope->parameter_count > 0) {
        Type** of_info = receiver != NULL ? receiver->as.declared.arguments : new_unknowns(c, node, info->scope, &made);
        for (int i = 0; i < info->scope->parameter_count; i++) {
            parameters[count]  = info->scope->parameters[i];
            arguments[count++] = of_info[i];
        }
    }
    if (own->parameter_count > 0) {
        Type** unknowns = new_unknowns(c, node, own, &made);
        for (int i = 0; i < own->parameter_count; i++) {
            parameters[count]  = own->parameters[i];
            arguments[count++] = unknowns[i];
        }
    }
    made.type = replace_parameters(&c->types, made.type, parameters, arguments, count);
    bool is_call = node->type == NODE_CALL || node->type == NODE_INVOKE;
    tell_whole(&made, is_call ? made.type->as.function.result : made.type);
    return made;
}

/* The type of a part of a value, whose type is `of`, from the type that is written for it. */
Type* part_of_value(Checker* c, Type* of, const TypeInfo* info, Type* type) {
    return replace_parameters(&c->types, type, info->scope->parameters, of->as.declared.arguments, info->scope->parameter_count);
}

/* ── Arguments ── */

/* What the arguments for a parameter of type T say about it. They follow the rules of the elements of a list. */
typedef struct {
    Type*           type; /* of the first one that isn't nil, without nil, or NULL */
    const Argument* first;
    const Argument* nil;  /* the first one that can be nil */
    bool            is_wrong;
} Given;

typedef struct {
    Checker*    c;
    const Made* made;
    Type*       place;  /* what the place of the result needs, if that says something, or NULL */
    Type*       bare;   /* the unknown type if the result is just a T or T?, or NULL */
    Given*      given;  /* for each unknown type of `made` */
} Search;

/* The T of a parameter of type T or T?. */
static Type* inner_type(Type* type) { return type->kind == TYPE_OPTIONAL ? type->as.not_nil : type; }

static int position_of(const Made* made, const Type* type) {
    for (int i = 0; i < made->count; i++) {
        if (made->unknowns[i] == type) return i;
    }
    return -1;
}

/* Uses what the place of the result needs. This is only wrong if the program is, too. */
static void start_with_place(Search* s, const Want* want) {
    Type* result = s->made->type;
    if (result->kind == TYPE_FUNCTION) result = result->as.function.result;
    if (want->use == DROPPED || want->type == NULL || result == NULL) return;
    Type* place = settled(want->type);
    if (place->kind == TYPE_UNKNOWN || place->kind == TYPE_ANY || place->kind == TYPE_ERROR) return;

    Type* inner = inner_type(result);
    if (position_of(s->made, inner) < 0) {
        if (could_fit(place, result)) fit(&s->c->types, without_nil(place), without_nil(result));
        return;
    }
    s->place      = want->or_nil || want->is_left_of_or ? optional_type(&s->c->types, place) : place;
    s->bare       = inner;
    bool is_exact = result == inner && place->kind != TYPE_OPTIONAL && !want->or_nil && !want->is_left_of_or && !want->is_hint;
    if (is_exact) fit(&s->c->types, inner, place);
}

/* If only the place of the result can still tell what T is, it does. */
static void end_with_place(Search* s) {
    if (s->bare != NULL && is_kind(s->bare, TYPE_UNKNOWN)) fit(&s->c->types, s->bare, s->place);
}

/* Checks an argument for a T that nothing has settled yet. */
static void unsettled_argument(Search* s, Argument* argument, Given* given) {
    Want want    = argument->want;
    want.is_hint = true;
    want.type    = given->type != NULL ? given->type : s->bare == inner_type(argument->want.type) ? s->place : NULL;
    Type* found  = settled(expression(s->c, argument->node, &want));
    argument->found = found;
    if (found->kind == TYPE_ERROR) given->is_wrong = true;
    if (can_be_nil(found) && given->nil == NULL && argument->want.type->kind != TYPE_OPTIONAL) given->nil = argument;
    if (given->type != NULL || is_lost(found) || found->kind == TYPE_NIL) return;
    given->type  = without_nil(found);
    given->first = argument;
}

/* Compares the arguments for a T with each other, or with what has settled it since then. */
static void join_arguments(Search* s, Argument* arguments, int count, Type* parameter, const Given* given) {
    Checker* c          = s->c;
    bool     is_settled = !is_kind(parameter, TYPE_UNKNOWN);
    if (given->is_wrong && !is_settled) quiet(parameter);
    if (!is_settled && given->type != NULL) {
        Want want = given->first->want;
        Type* all = given->nil != NULL ? optional_type(&c->types, given->type) : given->type;
        want.type = parameter;
        if (is_kind(finish(c, given->first->node, all, &want), TYPE_ERROR)) return;
    }
    for (int i = 0; i < count; i++) {
        Argument* argument = &arguments[i];
        if (inner_type(argument->want.type) != parameter || argument->found == NULL || is_lost(argument->found)) continue;
        if (!is_settled && (given->type == NULL || argument == given->first)) continue;
        if (!is_settled) {
            Text like = {.pool = &c->pool};
            add_text(&like, ", like %N", given->first->want.name);
            argument->want.like = like.chars;
            if (given->first->want.name == NULL) argument->want.like = ", like the one before it";
        }
        finish(c, argument->node, argument->found, &argument->want);
        argument->found = NULL;
    }
}

static bool is_function(const Node* node) { return without_brackets(node)->type == NODE_FUNCTION; }

/* Whether everything is known that a function written in place needs to be checked. */
static bool is_ready(const Argument* argument) {
    Type* type = without_nil(argument->want.type);
    if (type->kind != TYPE_FUNCTION) return true;
    const Node* parameter = without_brackets(argument->node)->as.function.parameters.first;
    for (int i = 0; parameter != NULL && i < type->as.function.count; parameter = parameter->next, i++) {
        if (parameter->as.annotation == NULL && is_kind(type->as.function.parameters[i], TYPE_UNKNOWN)) return false;
    }
    return true;
}

/* Checks the functions that are written in place, each one as soon as it is known what it gets. */
static void functions_in_place(Search* s, Argument* arguments, int count) {
    for (int left = 0; left < count; left++) {
        Argument* next = NULL;
        for (int i = 0; i < count; i++) {
            if (!arguments[i].is_left) continue;
            bool ready = is_ready(&arguments[i]);
            if (next == NULL || ready) next = &arguments[i];
            if (ready) break;
        }
        if (next == NULL) return;
        if (without_brackets(next->node)->as.function.result == NULL) end_with_place(s);
        next->is_left = false;
        expression(s->c, next->node, &next->want);
    }
}

/* Checks what a call, struct or variant gets, and finds out what its type parameters stand for. */
void check_arguments(Checker* c, const Made* made, Argument* arguments, int count, const Want* want) {
    Search s = {.c = c, .made = made};
    if (made->count == 0) {
        for (int i = 0; i < count; i++) expression(c, arguments[i].node, &arguments[i].want);
        return;
    }
    s.given = POOL_ARRAY(&c->pool, Given, made->count);
    start_with_place(&s, want);
    for (int i = 0; i < count; i++) {
        Argument* argument = &arguments[i];
        Type*     inner    = inner_type(argument->want.type);
        int       position = position_of(made, inner);
        if (position >= 0 && is_kind(inner, TYPE_UNKNOWN))
            unsettled_argument(&s, argument, &s.given[position]);
        else if (is_function(argument->node))
            argument->is_left = true;
        else {
            /* If the ones before are only nil, the place knows more than this one can tell. */
            if (s.bare != NULL && has_part(argument->want.type, s.bare)) {
                const Given* given = &s.given[position_of(made, s.bare)];
                if (given->type == NULL && given->nil != NULL) end_with_place(&s);
            }
            expression(c, argument->node, &argument->want);
        }
    }
    for (int i = 0; i < made->count; i++) join_arguments(&s, arguments, count, made->unknowns[i], &s.given[i]);
    functions_in_place(&s, arguments, count);
    end_with_place(&s);
    for (int i = 0; i < made->count; i++) {
        const Given* given = &s.given[i];
        if (given->type != NULL || given->nil == NULL || given->nil->found == NULL) continue;
        finish(c, given->nil->node, given->nil->found, &given->nil->want); /* only nil, with something else that tells the type */
    }
}

/* ── Messages about unknown types ── */

/* Adds how to write the type of something, as in "Write its type, as in def s: Stack<number> = Stack {}". */
static void add_example(Checker* c, Text* text, const Type* unknown, bool with_nil) {
    const Node* node   = unknown->as.unknown.node;
    Type*       whole  = unknown->as.unknown.whole;
    Type*       number = simple_type(TYPE_NUMBER);
    if (whole == NULL || !is_value_type(whole) || !has_part(whole, unknown)) {
        text_add_string(text, "Put an argument that tells it in a variable with a written type first");
        return;
    }
    Type* example = settled(example_of(&c->types, whole, with_nil ? optional_type(&c->types, number) : number));
    char  name[2] = "x";
    if (example->kind == TYPE_FUNCTION) name[0] = 'f';
    if (example->kind == TYPE_STRUCT || example->kind == TYPE_ENUM) name[0] = (char)(example->as.declared.name.start[0] | 0x20);
    if (name[0] < 'a' || name[0] > 'z') name[0] = 'x';
    add_text(text, "Write its type, as in def %s: %Y = ", name, example);
    if (node->length <= 40 && memchr(node->start, '\n', (size_t)node->length) == NULL) text_add(text, node->start, node->length);
    else                                                                              text_add_string(text, "...");
}

/* What an unknown type is: "what the empty list on line 5 holds" or "what T of Stack stands for on line 5". */
static void add_unknown(Text* text, const Type* unknown) {
    const Node* node      = unknown->as.unknown.node;
    const Type* parameter = unknown->as.unknown.parameter;
    if (parameter != NULL)
        add_text(text, "what %N of %N stands for on line %d", &parameter->as.parameter.name, &parameter->as.parameter.owner, node->line);
    else
        add_text(text, "what the empty %s on line %d holds", node->type == NODE_LIST ? "list" : "map", node->line);
}

/* Something whose type is needed now, but only depends on what isn't known yet. */
Type* report_unknown(Checker* c, const Node* node, Type* type) {
    if (type->as.unknown.quiet) return simple_type(TYPE_ERROR);
    const Node* empty = type->as.unknown.node;
    Text        text  = {.pool = &c->pool};
    text_add_string(&text, "The type of this isn't known yet, because nothing before it tells ");
    add_unknown(&text, type);
    text_add_string(&text, ". ");
    if (type->as.unknown.parameter != NULL) add_example(c, &text, type, false);
    else add_text(&text, "Write its type, as in %s", empty->type == NODE_LIST ? "def names: [string] = []" : "def ages: {string: number} = {}");
    report_text(c, node->start, node->length, &text);
    quiet(type);
    return simple_type(TYPE_ERROR);
}

/* nil for something whose type isn't known yet. */
void report_nil_for_unknown(Checker* c, const Node* node, Type* type) {
    if (type->as.unknown.quiet) return;
    const Node* empty = type->as.unknown.node;
    Text        text  = {.pool = &c->pool};
    if (type->as.unknown.parameter != NULL) {
        text_add_string(&text, "Nothing before this tells ");
        add_unknown(&text, type);
        text_add_string(&text, " besides nil. ");
        add_example(c, &text, type, true);
    } else {
        add_text(&text, "Nothing before this tells what the empty %s on line %d can hold besides nil. Write its type, as in %s",
                 empty->type == NODE_LIST ? "list" : "map", empty->line,
                 empty->type == NODE_LIST ? "def names: [string?] = []" : "def ages: {string: number?} = {}");
    }
    report_text(c, node->start, node->length, &text);
}

/* Reports what is still unknown at the end of the program. */
void check_unknown(Checker* c) {
    const Node* last = NULL; /* one message for each place */
    for (Type* type = c->types.first_unknown; type != NULL; type = type->as.unknown.next) {
        if (type->as.unknown.settled != NULL || type->as.unknown.quiet) continue;
        const Node* node = type->as.unknown.node;
        if (type->as.unknown.parameter != NULL && node != last) {
            const Type* parameter = type->as.unknown.parameter;
            Text        text      = {.pool = &c->pool};
            add_text(&text, "Nothing tells what %N of %N stands for here. ", &parameter->as.parameter.name, &parameter->as.parameter.owner);
            add_example(c, &text, type, false);
            report_text(c, node->start, node->length, &text);
        } else if (node->type == NODE_LIST) {
            report(c, node, "Nothing tells what this empty list holds. Write its type, as in def names: [string] = []");
        } else if (node->type == NODE_MAP) {
            report(c, node, "Nothing tells what this empty map holds. Write its type, as in def ages: {string: number} = {}");
        }
        last = node;
    }
}
