#include "check_parts.h"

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
        Want  want = {.use = NEEDED, .type = known, .exact = true, .what = "In the function needed here, %N", .name = name};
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
 * out. `info` is that of its struct or enum if this is a method, and `self` the type
 * of that parameter, or else they are NULL.
 * `known` is the type needed where the function is used, an error or NULL.
 */
Function* prepare_function(Checker* c, const Node* node, const Token* name, Scope* outer, TypeInfo* info,
                           Type* self, Type* known) {
    const NodeList* parameters = &node->as.function.parameters;
    bool            lost       = known != NULL && known->kind == TYPE_ERROR;
    Function*       function   = POOL_NEW(&c->pool, Function);
    function->node  = node;
    function->scope = new_scope(c, outer);
    function->info  = info;
    if (name != NULL) function->name = *name;
    add_type_parameters(c, function->scope, &function->name, &node->as.function.type_parameters, true);
    check_parameter_names(c, function->scope);
    /* What is declared inside can depend on the type parameters, so it can't leave. */
    if (function->scope->parameter_count > 0 || (info != NULL && info->scope->parameter_count > 0))
        function->scope->enum_level = function->scope->level;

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
    check_used_in_function(c, function);
    return function;
}

/* What the result of a function must be. */
static Want result_want(const Function* function, Type* type) {
    bool named = function->name.length > 0;
    return (Want){.use = NEEDED, .type = type, .name = &function->name,
                  .what = named ? "The result of %N" : "The result of this function"};
}

/* Whether the function is one of the top level or a method of a type there, which any code can call. */
static bool is_top_level(const Checker* c, const Function* function) {
    const Scope* outer = function->scope->outer;
    if (function->declaration != NULL) outer = outer->outer; /* past the scope of its type */
    return outer == &c->globals && function->name.length > 0;
}

/* The result of a function with '=', from the value after that and from what each `return` gives. */
static Type* found_result(Checker* c, const Function* function, Type* value) {
    const Node* body       = function->node->as.function.body;
    Type*       returned   = c->context->result;
    bool        can_be_nil = c->context->returns_nil || is_kind(value, TYPE_NIL) || is_kind(value, TYPE_OPTIONAL);
    Type*       result     = without_nil(value);
    if (returned == NULL) {
        if (c->context->returns_nil && result->kind == TYPE_NOTHING) {
            report(c, body, "This function can give back nil or nothing, but not one or the other");
            return simple_type(TYPE_ERROR);
        }
        if (result->kind == TYPE_NEVER && !can_be_nil) return simple_type(TYPE_NOTHING);
        if (is_only_nil(result)) result = simple_type(TYPE_NEVER);
    } else if (is_lost(result) || is_only_nil(result)) {
        result = returned;
    } else if (is_kind(returned, TYPE_NOTHING) != (result->kind == TYPE_NOTHING)) {
        report(c, body, "This function can give back a value or nothing, but not one or the other");
        return returned;
    } else {
        if (fit_value(&c->types, returned, result, true) != FITS) {
            Want want = result_want(function, returned);
            want.like = ", like after the first return";
            report_mismatch(c, body, value, &want);
        }
        result = returned;
    }
    result = settled(or_nil(c, result, can_be_nil));
    if (!is_only_nil(result)) return result;
    report(c, body, "This function always gives back nil, which doesn't tell what else it can be. "
                    "Write the type of its result, as in -> number?");
    return simple_type(TYPE_ERROR);
}

/* Reports a result that takes a value out of the block with its enum. */
static Type* leaving_result(Checker* c, const Function* function, const Node* node, Type* result) {
    /* What a method gives back can get to all places that a value of its type can get to. */
    const Scope* outer   = function->scope->outer;
    bool         is_method = function->declaration != NULL;
    const Type*  leaving = leaves_block(result, is_method ? outer->enum_level : outer->level, function->scope, is_method ? outer : NULL);
    return leaving == NULL ? result : report_leaving(c, node, leaving);
}

/* Checks the code of a function, unless that was already done. */
void check_function(Checker* c, Function* function) {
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
    flow_enter(&c->flow, &context.body, !is_top_level(c, function));

    int i = 0;
    for (const Node* parameter = node->as.function.parameters.first; parameter != NULL; parameter = parameter->next)
        add_variable(c, c->scope, &parameter->as.name, type->as.function.parameters[i++]);
    if (node->as.function.needs != NULL) {
        Ways needs = condition(c, node->as.function.needs, "The condition after needs", "needs ", "");
        goes_on(c, &needs.yes, &needs.no);
    }

    Want want = result_want(function, result);
    if (node->as.function.is_native) {
        /* Written in C, which keeps to its types. */
    } else if (body->type == NODE_BLOCK) {
        bool gives_nothing   = is_kind(result, TYPE_NOTHING);
        Type* value          = statements(c, body, gives_nothing ? &DROP : &want);
        function->last_value = value;
    } else if (result == NULL) {
        Type* value          = found_result(c, function, expression(c, body, &ANY_RESULT));
        function->last_value = leaving_result(c, function, body, value);
        /* It is an error by now if the function needs its own result. */
        if (type->as.function.result == NULL) type->as.function.result = function->last_value;
        check_used_in_function(c, function);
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

    flow_leave(&c->flow);
    c->context         = outer_context;
    c->scope           = outer_scope;
    function->progress = DONE;
}

/* Returns the type of a function, whose result it works out if it has to. */
Type* type_of_function(Checker* c, Function* function) {
    Type* type = function->type;
    if (type->as.function.result != NULL) return type;
    /* In a block, the code of a method can use variables that the checker doesn't know before it gets there. */
    if (function->progress == NOT_STARTED && is_top_level(c, function) && c->depth <= JUMP_DEPTH_MAX) {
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
 * The type of a function that gives nothing back as one that gives nil, as the VM sees it, in
 * a place that needs one that gives back what `known` doesn't tell yet. That is then nil, too.
 */
static bool may_give_nil(const Want* want, Type* needed) {
    return want->nothing_as_nil && (is_kind(needed, TYPE_UNKNOWN) || is_kind(needed, TYPE_NIL));
}

static Type* gives_nil(Checker* c, Type* known, const Type* type) {
    fit(&c->types, known->as.function.result, written_nil_type());
    Type* nil_giving = function_type(&c->types, type->as.function.count);
    for (int i = 0; i < type->as.function.count; i++) nil_giving->as.function.parameters[i] = type->as.function.parameters[i];
    nil_giving->as.function.about  = type->as.function.about;
    nil_giving->as.function.result = written_nil_type();
    return nil_giving;
}

Type* nothing_as_nil(Checker* c, Type* type, const Want* want) {
    if (!want->nothing_as_nil || want->type == NULL || type->kind != TYPE_FUNCTION || !is_kind(type->as.function.result, TYPE_NOTHING))
        return type;
    Type* known = settled(without_nil(want->type));
    if (known->kind != TYPE_FUNCTION || known->as.function.count != type->as.function.count || !may_give_nil(want, known->as.function.result))
        return type;
    return gives_nil(c, known, type);
}

/*
 * A function without a name. It takes what isn't written of its type from `want`.
 */
Type* function_value(Checker* c, const Node* node, const Want* want) {
    Type* known = want->use != DROPPED && want->type != NULL ? without_nil(want->type) : NULL;
    if (known != NULL && known->kind != TYPE_FUNCTION && known->kind != TYPE_ERROR) known = NULL;

    int mistakes = c->errors.count;
    int count    = node->as.function.parameters.count;
    if (known != NULL && known->kind == TYPE_FUNCTION && known->as.function.count != count) {
        report(c, node, "The function needed here takes %A, but this one takes %A", known->as.function.count, count);
        known = simple_type(TYPE_ERROR);
    }
    Function* function = prepare_function(c, node, NULL, c->scope, NULL, NULL, known);
    Type*     type     = function->type;
    becomes_value(c, &function->code);

    if (known != NULL && known->kind == TYPE_FUNCTION) {
        Type*       needed  = known->as.function.result;
        Type*       result  = type->as.function.result;
        const Node* written = node->as.function.result;
        if (written != NULL) {
            if (is_kind(needed, TYPE_NOTHING))
                report(c, written, "The function needed here gives nothing back, so there can be no '->'");
            else if (fit(&c->types, needed, result) != FITS)
                report(c, written, "The function needed here gives back %T, but this one gives back %T", needed, result);
        } else if (result == NULL) {
            /* One that isn't known yet tells nothing, but the code can. */
            if (!is_kind(needed, TYPE_ERROR) && !is_kind(needed, TYPE_UNKNOWN)) type->as.function.result = needed;
        } else if (is_kind(needed, TYPE_NOTHING)) {
            function->must_give_nothing = true;
        } else if (may_give_nil(want, needed)) {
            /* see gives_nil() */
        } else if (is_value_type(needed)) {
            if (has_gaps(needed)) report(c, node, "The function needed here gives back a value, so add '->' and its type after the parameters");
            else report(c, node, "The function needed here gives back %T, so add '-> %Y' after the parameters", needed, needed);
            type->as.function.result = needed;
        }
    }
    bool wrong = c->errors.count > mistakes;
    check_function(c, function);
    if (!wrong && known != NULL && known->kind == TYPE_FUNCTION && may_give_nil(want, known->as.function.result) &&
        is_kind(type->as.function.result, TYPE_NOTHING))
        return gives_nil(c, known, type);
    if (!wrong && known != NULL && known->kind == TYPE_FUNCTION && is_kind(known->as.function.result, TYPE_UNKNOWN) &&
        is_kind(type->as.function.result, TYPE_NOTHING)) {
        report(c, node, "The function needed here gives back a value, but this one gives nothing back");
        quiet(known);
        return simple_type(TYPE_ERROR);
    }
    return wrong ? simple_type(TYPE_ERROR) : type;
}

/* `return value;` or `return;`. */
void return_statement(Checker* c, const Node* node) {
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
        Type* first    = c->context->result;
        bool  only_nil = first == NULL && c->context->returns_nil;
        if (value == NULL) {
            if (only_nil)
                report(c, node, "This gives nothing back, but the first return of this function gives nil");
            else if (first == NULL) c->context->result = simple_type(TYPE_NOTHING);
            else if (is_value_type(first))
                report(c, node, "This gives nothing back, but the first return of this function gives %T", first);
            return;
        }
        if (first != NULL && is_kind(first, TYPE_NOTHING)) {
            report(c, node, "This gives back a value, but the first return of this function gives nothing");
            first = simple_type(TYPE_ERROR);
        }
        Want want   = result_want(function, first);
        want.or_nil = true;
        want.like   = ", like after the first return";
        Type* type  = settled(leaving_result(c, function, value, expression(c, value, &want)));
        if (type->kind == TYPE_NIL || type->kind == TYPE_OPTIONAL) c->context->returns_nil = true;
        if (type->kind == TYPE_NIL) return;
        if (first == NULL || is_kind(first, TYPE_ERROR)) c->context->result = kept(without_nil(type));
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

/* ── Calls ── */

/* Checks arguments that belong to no parameter. */
static void other_arguments(Checker* c, const Node* argument) {
    Want any = anything();
    for (; argument != NULL; argument = argument->next) expression(c, argument, &any);
}

/* The parameters of a function from position `first` on, as in "(name: string, age: number)". */
static void add_parameters(Text* text, const Type* type, int first) {
    const Function* function = type->as.function.about;
    if (function != NULL) type = function->type; /* with its type parameters */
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
static Type* call_function(Checker* c, const Node* node, const Made* made, const Token* name, int skip, const Want* want) {
    Type*           type     = made->type;
    const Function* function = type->as.function.about;
    int             expected = type->as.function.count - skip;
    int             count    = node->as.parts.count;
    const Node*     argument = node->as.parts.first;
    int             given    = 0;
    Argument*       list     = POOL_ARRAY(&c->pool, Argument, expected);

    for (; argument != NULL && given < expected; argument = argument->next, given++) {
        list[given].node = argument;
        list[given].want = (Want){.use = NEEDED, .type = type->as.function.parameters[skip + given],
                                  .what = "Argument %d", .position = given + 1};
        if (function != NULL) {
            list[given].want.what           = "%N";
            list[given].want.name           = &parameter_of(function, skip + given)->as.name;
            list[given].want.nothing_as_nil = function->node->as.function.is_native;
        }
    }
    const Node* extra = argument;
    check_arguments(c, made, list, given, want);
    other_arguments(c, extra);

    /* Parameters at the end that can be left out, which only the standard library has, see parameters() in parser.c. */
    int required = expected;
    if (function != NULL) {
        required = 0;
        int i    = 0;
        for (const Node* parameter = function->node->as.function.parameters.first; parameter != NULL; parameter = parameter->next, i++) {
            if (i >= skip && parameter->as.at.length == 0) required = i - skip + 1;
        }
    }
    ((Node*)node)->as.nils = (u8)(count >= required && count < expected ? expected - count : 0);

    if (count > expected || count < required) {
        for (int i = 0; i < made->count; i++) quiet(made->unknowns[i]);
        Text text = {.pool = &c->pool};
        if (name != NULL) add_text(&text, "%N", name);
        else              add_text(&text, "This function");
        if (required < expected) add_text(&text, " takes %d to %d arguments ", required, expected);
        else                     add_text(&text, " takes %A ", expected);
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

static Type* wrong_argument(Checker* c, const Node* node, const Token* name, Type* type, const char* rule) {
    if (type->kind == TYPE_UNKNOWN)  return report_unknown(c, node, type);
    if (type->kind == TYPE_OPTIONAL) return never_nil(c, node, type, "using %N", name);
    if (!is_lost(type)) report(c, node, "%s, but this is %H", rule, type);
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
        else                         result = wrong_argument(c, first, name, type, "push adds to a list");
        second.what = "A new element of this list";
        has_effect(c, node);
        break;
    case BUILT_IN_LEN:
        result = simple_type(TYPE_NUMBER);
        if (type->kind != TYPE_STRING && type->kind != TYPE_LIST && type->kind != TYPE_MAP)
            result = wrong_argument(c, first, name, type, "len takes a string, a list or a map");
        break;
    case BUILT_IN_HAS:
        result = simple_type(TYPE_BOOL);
        if (type->kind == TYPE_MAP) second.type = type->as.collection.key;
        else                        result = wrong_argument(c, first, name, type, "has looks for a key in a map");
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

/* Reports that a struct or enum itself can't be called. */
static Type* report_not_called(Checker* c, const char* start, int length, const TypeInfo* info) {
    const Token* name = shown(c, info);
    Text         text = {.pool = &c->pool};
    add_text(&text, is_enum(info) ? "%N is an enum, so its values are created with the name of a variant, which comes after a '.'"
                                  : "%N is a struct, so its values are created with their fields: %N { ... }", name, name);
    report_text(c, start, length, &text);
    return simple_type(TYPE_ERROR);
}

/* `left(...)`. */
Type* call_value(Checker* c, const Node* node, Type* left, const Want* want) {
    const Node* callee = node->left;
    left               = settled(left);
    if (left->kind == TYPE_BUILT_IN) return call_built_in(c, node, left->as.built_in);
    if (left->kind == TYPE_STRUCT_ITSELF || left->kind == TYPE_ENUM_ITSELF)
        left = report_not_called(c, callee->start, callee->length, left->as.declared.info);
    left = never_nil(c, callee, finish(c, callee, left, &ANY_VALUE), "calling it", NULL);
    if (left->kind == TYPE_FUNCTION) {
        const Variable* variable = callee->type == NODE_VARIABLE ? find_variable(c, &callee->as.name) : NULL;
        calls_code(c, node, variable != NULL && variable->function != NULL ? &variable->function->code : NULL);
        Made made = {.type = left};
        if (variable != NULL && variable->function != NULL) made = use_function(c, node, variable->function, NULL);
        return call_function(c, node, &made, name_of(callee), 0, want);
    }
    if (left->kind == TYPE_UNKNOWN) report_unknown(c, callee, left);
    else if (!is_lost(left))        report(c, callee, "Only functions can be called, but this is %H", left);
    other_arguments(c, node->as.parts.first);
    return simple_type(TYPE_ERROR);
}

/* `left.name(...)`. */
Type* invoke_method(Checker* c, const Node* node, Type* left, const Want* want) {
    const Token* name = &node->as.name;
    left              = settled(left);
    bool itself       = left->kind == TYPE_STRUCT_ITSELF || left->kind == TYPE_ENUM_ITSELF;
    note(c, name, NOTE_MEMBER, NULL, left);
    if (itself || left->kind == TYPE_STRUCT || left->kind == TYPE_ENUM) {
        TypeInfo*      info    = left->as.declared.info;
        Function*      method  = find_method(info, name);
        const Variant* variant = find_variant(info->type, name);
        if (itself && variant != NULL) note(c, name, NOTE_VARIANT, variant, NULL);
        else if (method != NULL)       note(c, name, NOTE_METHOD, method, NULL);
        if (itself && variant != NULL) return variant_value(c, node, info, variant, want);
        if (method != NULL && !can_use_method(c, method, name)) {
            other_arguments(c, node->as.parts.first);
            return simple_type(TYPE_ERROR);
        }
        if (method != NULL && method->has_self != itself) {
            Made made = use_method(c, node, method, itself ? NULL : left);
            return call_function(c, node, &made, name, itself ? 0 : 1, want);
        }
        if (method != NULL) {
            if (itself) report_token(c, name, "%N has self, so it is called on a value and not on %N itself", name, shown(c, info));
            else        report_token(c, name, is_enum(info) ? "%N has no self, so it is called on the enum: %N.%N()"
                                                            : "%N has no self, so it is called on the struct: %N.%N()",
                                     name, shown(c, info), name);
            other_arguments(c, node->as.parts.first);
            return simple_type(TYPE_ERROR);
        }
    }
    Type* type;
    if (left->kind == TYPE_MODULE_ITSELF) {
        Variable* variable = find_in_module(c, left->as.module, name);
        if (variable != NULL) note(c, name, NOTE_VARIABLE, variable, NULL);
        type               = variable != NULL ? settled(type_of_variable(c, variable)) : simple_type(TYPE_ERROR);
        if (variable != NULL && variable->function != NULL && type->kind == TYPE_FUNCTION) {
            calls_code(c, node, &variable->function->code);
            Made made = use_function(c, node, variable->function, NULL);
            return call_function(c, node, &made, name, 0, want);
        }
        if (type->kind == TYPE_STRUCT_ITSELF || type->kind == TYPE_ENUM_ITSELF)
            type = report_not_called(c, name->start, name->length, type->as.declared.info);
    } else {
        type = settled(get_field(c, node, left, &ANY_VALUE)); /* a field can hold a function, too */
    }
    if (type->kind == TYPE_FUNCTION) {
        calls_code(c, node, NULL);
        Made made = {.type = type};
        return call_function(c, node, &made, name, 0, want);
    }
    if (type->kind == TYPE_UNKNOWN) {
        report_unknown(c, node->left, type);
    } else if (type->kind == TYPE_OPTIONAL) {
        report_token(c, name, "%N can be nil. A check only counts for a variable, so copy it to one and check that before calling it",
                     name);
    } else if (!is_lost(type)) {
        report_token(c, name, "Only functions can be called, but %N is %H", name, type);
    }
    other_arguments(c, node->as.parts.first);
    return simple_type(TYPE_ERROR);
}

/* ── Variables ── */

/* Checks a top-level variable and finds its type. `is_jump` tells that this isn't at its line. */
void check_global(Checker* c, Variable* variable, bool is_jump) {
    variable->progress = STARTED;

    Context*     outer_context = c->context;
    Scope*       outer_scope   = c->scope;
    const Token* outer_jump    = c->jumped_to;
    Body         body;
    if (is_jump) {
        flow_enter(&c->flow, &body, false);
        body.is_top_level = true;
        c->jumped_to      = &variable->name;
    }
    c->context             = NULL;
    c->scope               = &c->globals;
    const Node* statement  = c->statement;
    c->statement           = variable->node;
    Type* type             = variable_value(c, variable->node, variable->type);
    if (variable->type == NULL) variable->type = type;

    if (is_jump) flow_leave(&c->flow);
    c->jumped_to       = outer_jump;
    c->statement       = statement;
    c->context         = outer_context;
    c->scope           = outer_scope;
    variable->progress = DONE;
}

Type* type_of_variable(Checker* c, Variable* variable) {
    if (variable->ambiguous) return simple_type(TYPE_ERROR);
    if (variable->function != NULL) return type_of_function(c, variable->function);
    if (variable->type != NULL) return variable->type;
    if (variable->progress == NOT_STARTED && c->depth <= JUMP_DEPTH_MAX) {
        check_global(c, variable, true);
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
Variable* existing_variable(Checker* c, const Token* name) {
    Variable* variable = find_variable(c, name);
    note(c, name, NOTE_VARIABLE, variable, NULL);
    if (variable != NULL) return variable;
    const Node* later = find_further_down(c, name);
    if (later != NULL)
        report_token(c, name, "%N is only defined on line %d, and in a block a name can only be used after its definition",
                     name, later->as.name.line);
    else
        report_token(c, name, "There is nothing called %N", name);
    return NULL;
}

/* The type of what `node` gets from a variable. */
Type* value_of_variable(Checker* c, const Node* node, Variable* variable) {
    bool is_called = node->outer != NULL && node->outer->type == NODE_CALL;
    if (variable->function != NULL && !is_called) becomes_value(c, &variable->function->code);
    Type* type = settled(type_of_variable(c, variable));
    if (variable->function != NULL && !is_called) return use_function(c, node, variable->function, NULL).type;
    if (type->kind != TYPE_OPTIONAL || variable->tracked == NULL) return type;
    return flow_not_nil(&c->flow, variable->tracked, node->start) ? without_nil(type) : type;
}

Type* variable_use(Checker* c, const Node* node) {
    Variable* variable = existing_variable(c, &node->as.name);
    return variable != NULL ? value_of_variable(c, node, variable) : simple_type(TYPE_ERROR);
}

/* Whether a value of this type can be nil. After a mistake, the answer that leads to no other error. */
bool can_be_nil(Type* value) { return is_kind(value, TYPE_NIL) || is_kind(value, TYPE_OPTIONAL); }

/*
 * Whether a variable is known not to be nil after it got a value of this type. If
 * that isn't known yet, it can still turn out to be a T?. A type parameter doesn't have
 * that problem, because it stays the same type here, whatever it stands for.
 */
bool is_not_nil(Type* value) { return !can_be_nil(value) && !is_kind(value, TYPE_UNKNOWN); }

Type* assign(Checker* c, const Node* node) {
    const Token* name     = &node->as.name;
    Variable*    variable = existing_variable(c, name);
    Type*        type     = variable != NULL ? settled(type_of_variable(c, variable)) : simple_type(TYPE_ERROR);
    if (variable != NULL && variable->use != NULL && !is_lost(type)) {
        if (type->kind == TYPE_MODULE_ITSELF) report_token(c, name, "%N is a module, so it can't be changed", name);
        else                                  report_outside(c, name, variable, variable->from);
        type     = simple_type(TYPE_ERROR);
        variable = NULL;
    }
    if (type->kind == TYPE_STRUCT_ITSELF || type->kind == TYPE_ENUM_ITSELF || type->kind == TYPE_BUILT_IN) {
        report_token(c, name, type->kind == TYPE_BUILT_IN      ? "%N is built in, so it can't be changed"
                              : type->kind == TYPE_ENUM_ITSELF ? "%N is an enum, so it can't be changed"
                                                               : "%N is a struct, so it can't be changed", name);
        type = simple_type(TYPE_ERROR);
    }
    if (variable != NULL && variable->function != NULL) {
        variable->function->code.is_replaced = true;
        if (variable->function->scope->parameter_count > 0) {
            report_token(c, name, "%N has type parameters, so it can't be changed", name);
            type = simple_type(TYPE_ERROR);
        }
    }
    Want  want  = {.use = NEEDED, .type = type, .what = "%N", .name = name};
    Type* value = expression(c, node->as.value, &want);
    has_effect(c, node);
    if (variable != NULL && variable->tracked != NULL) flow_set(&c->flow, variable->tracked, is_not_nil(value));
    return type_after(type, value);
}
