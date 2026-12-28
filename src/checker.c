#include "checker.h"
#include "check_parts.h"
#include "index.h"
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

/* ── All expressions ── */

/* Finds the type of an expression. `left` is that of its left part, if it has one. */
static Type* expression_after_left(Checker* c, const Node* node, Type* left, const Want* want) {
    switch (node->type) {
    case NODE_NUMBER:       return simple_type(TYPE_NUMBER);
    case NODE_STRING:       return simple_type(TYPE_STRING);
    case NODE_LITERAL:
        return simple_type(node->as.op == TokenNil ? TYPE_NIL : TYPE_BOOL);
    case NODE_GROUPING:     return expression(c, node->as.value, want);
    case NODE_UNARY:        return node->as.op == TokenMinus ? negative(c, node) : either_way(c, node);
    case NODE_BINARY:       return binary_operator(c, node, left);
    case NODE_AND:
    case NODE_OR:           return either_way(c, node);
    case NODE_VARIABLE:     return variable_use(c, node);
    case NODE_ASSIGN:       return assign(c, node);
    case NODE_CALL:         return call_value(c, node, left, want);
    case NODE_GET_FIELD:    return get_field(c, node, left, want);
    case NODE_SET_FIELD:    return set_field(c, node, left);
    case NODE_INVOKE:       return invoke_method(c, node, left, want);
    case NODE_GET_INDEX:    return index_value(c, node, left);
    case NODE_SET_INDEX:    return set_index(c, node, left);
    case NODE_LIST:         return list_value(c, node, want);
    case NODE_MAP:          return map_value(c, node, want);
    case NODE_STRUCT_VALUE: return struct_value(c, node, left, want);
    case NODE_IF:           return if_expression(c, node, want);
    case NODE_FUNCTION:     return function_value(c, node, want);
    case NODE_MATCH:        return match_expression(c, node, want);
    default:                return cannot_check(c, node);
    }
}

/* Whether the type of an expression can have more parts than all types before it. */
static bool makes_type(const Node* node) {
    return node->type == NODE_CALL || node->type == NODE_INVOKE || node->type == NODE_STRUCT_VALUE || node->type == NODE_LIST ||
           node->type == NODE_MAP || node->type == NODE_GET_FIELD;
}

Type* expression(Checker* c, const Node* node, const Want* want) {
    const Node* part = node;
    Type*       type = NULL;
    c->depth++;
    while (part->left != NULL) part = part->left;
    for (; part != node; part = part->outer) type = expression_after_left(c, part, type, &ANY_VALUE);
    type = expression_after_left(c, node, type, want);
    c->depth--;
    if (makes_type(node) && (c->types.gave_up || is_too_big(type))) {
        c->types.gave_up = false;
        if (!is_kind(type, TYPE_ERROR)) report(c, node, "There are too many types inside each other to check this");
        quiet(type);
        return simple_type(TYPE_ERROR);
    }
    /* These have passed on what is needed to the expressions in them. */
    if (node->type == NODE_GROUPING || node->type == NODE_IF || node->type == NODE_MATCH) return type;
    return finish(c, node, type, want);
}

/* ── Statements ── */

/* The value of a `def`, with its written type or NULL. Returns the type that the variable has. */
Type* variable_value(Checker* c, const Node* node, Type* written) {
    const Token* name = &node->as.name;
    if (node->as.value == NULL) {
        if (written == NULL) {
            report_token(c, name, "%N needs a value or a type, as in def %N: number?", name, name);
            return simple_type(TYPE_ERROR);
        }
        if (!is_kind(written, TYPE_ERROR) && !is_kind(written, TYPE_OPTIONAL))
            report_token(c, name, "%N must be %T, but it has no value. Give it one with '='", name, written);
        return written;
    }
    Want  want = {.use = NEEDED, .type = written, .what = "%N", .name = name};
    Type* type = expression(c, node->as.value, &want);
    flow_find(&c->flow, name)->starts_not_nil = is_not_nil(type);
    if (written != NULL) return written;
    return is_only_nil(type) ? report_only_nil(c, node->as.value, name) : kept(type);
}

static Variable* find_declared(Variable* variable, const Node* node) {
    while (variable->node != node) variable = variable->next;
    return variable;
}

static void variable_declaration(Checker* c, const Node* node) {
    Tracked* tracked = flow_find(&c->flow, &node->as.name);
    if (c->scope == &c->globals) {
        Variable* variable = find_declared(c->globals.variables, node);
        if (variable->progress == NOT_STARTED) check_global(c, variable, false);
        else flow_forget(&c->flow, node->start, node->start + node->length, NULL); /* what its value changes, it does now */
    } else {
        Type* written = node->as.annotation != NULL ? written_type(c, node->as.annotation) : NULL;
        add_variable(c, c->scope, &node->as.name, variable_value(c, node, written));
    }
    flow_set(&c->flow, tracked, tracked->starts_not_nil);
}

static void function_declaration(Checker* c, const Node* node) {
    if (c->scope == &c->globals) {
        check_function(c, find_declared(c->globals.variables, node)->function);
        return;
    }
    Function* function = prepare_function(c, node->as.value, &node->as.name, c->scope, NULL, NULL, NULL);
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

/* A struct or an enum. */
static void type_declaration(Checker* c, const Node* node) {
    TypeName* type_name = c->scope->type_names;
    while (type_name->node != node) type_name = type_name->next;
    TypeInfo* info    = type_name->info;
    info->last_effect = c->scope->last_effect;
    if (c->scope != &c->globals) add_variable(c, c->scope, &node->as.name, info->itself);
    for (int i = 0; i < info->field_count; i++) check_default(c, info, &info->fields[i]);
    info->defaults_checked = true;
}

static bool is_true(const Node* node) {
    while (node->type == NODE_GROUPING) node = node->as.value;
    return node->type == NODE_LITERAL && node->as.op == TokenTrue;
}

/*
 * Loops go over their code only once here. What is known at the start of it must also
 * hold after it has run, so all variables that get a new value there are forgotten first.
 */
static void forget_changes(Checker* c, const char* start, const Node* node) {
    flow_forget(&c->flow, start, node->start + node->length, node);
}

/*
 * The code of a loop, from the point where its condition is checked, or for a for-in
 * where the next element is taken. Nothing that it finds out counts after the loop,
 * except what is known at a `break`. A `continue` doesn't have to add anything, because
 * the condition and the step already know nothing about what the code changes.
 *
 * `yes` is what the condition knows if it is true, and `no` if it is false, which stays
 * the case after the loop. Returns whether the loop never ends.
 */
static bool loop_body(Checker* c, const Node* node, Ways* ways) {
    const Node* condition = node->as.loop.condition;
    bool        only_by_break = node->type != NODE_FOR_IN && (condition == NULL || is_true(condition));
    Loop*       outer         = c->loop;
    Loop        loop          = {.mark = flow_mark(&c->flow)};
    flow_apply(&c->flow, &ways->yes);
    if (node->type == NODE_FOR && node->as.loop.step != NULL) { /* it runs after the body */
        int before = flow_mark(&c->flow);
        flow_forget(&c->flow, node->as.loop.body->start, node->start + node->length, NULL);
        expression(c, node->as.loop.step, &DROP);
        flow_undo(&c->flow, before);
    }
    c->loop = &loop;
    block(c, node->as.loop.body, &DROP);
    c->loop = outer;
    flow_undo(&c->flow, loop.mark);

    bool has_break = loop.breaks.reached;
    if (has_break) {
        if (only_by_break) ways->no.reached = false;
        ways->no = flow_join(&c->flow, &ways->no, &loop.breaks);
    }
    flow_apply(&c->flow, &ways->no);
    return only_by_break && !has_break;
}

static void break_statement(Checker* c) {
    Outcome here    = flow_since(&c->flow, c->loop->mark);
    c->loop->breaks = flow_join(&c->flow, &c->loop->breaks, &here);
}

/* The loops return whether they never end, except by a `return`. */
static bool while_statement(Checker* c, const Node* node) {
    forget_changes(c, node->start, node);
    Ways ways = condition(c, node->as.loop.condition, "The condition of a while", "while ", " { }");
    return loop_body(c, node, &ways);
}

/* Whether a type is Channel<T> of std.tasks, which a for goes over, too. */
static bool is_channel(const Type* type) {
    if (type->kind != TYPE_STRUCT || type->as.declared.argument_count != 1) return false;
    const TypeInfo* info = type->as.declared.info;
    return info->node->as.has_semicolon && token_is(&info->name, "Channel");
}

static void for_in_statement(Checker* c, const Node* node) {
    const Node* list = node->as.loop.list;
    Type*       type = never_nil(c, list, expression(c, list, &ANY_VALUE), "going over it", NULL);
    Type*       item = simple_type(TYPE_ERROR);
    if      (type->kind == TYPE_LIST)    item = type->as.collection.element;
    else if (type->kind == TYPE_MAP)     item = type->as.collection.key;
    else if (is_channel(type))           item = type->as.declared.arguments[0];
    else if (type->kind == TYPE_UNKNOWN) report_unknown(c, node->as.loop.list, type);
    else if (!is_lost(type)) report(c, node->as.loop.list, "A for goes over a list, a map or a channel, but this is %H", type);

    Scope* outer = c->scope;
    c->scope     = new_scope(c, outer);
    add_variable(c, c->scope, &node->as.loop.name, item);
    Ways ways = {.yes.reached = true, .no.reached = true};
    forget_changes(c, node->as.loop.body->start, node);
    loop_body(c, node, &ways);
    c->scope = outer;
}

static bool for_statement(Checker* c, const Node* node) {
    const Node* start = node->as.loop.start;
    Scope*      outer = c->scope;
    c->scope          = new_scope(c, outer);
    if (start != NULL && start->type == NODE_DEF_VARIABLE) variable_declaration(c, start);
    else if (start != NULL)                                expression(c, start->as.value, &DROP);

    Ways ways = {.yes.reached = true};
    forget_changes(c, start != NULL ? start->start + start->length : node->start, node);
    if (node->as.loop.condition != NULL) ways = condition(c, node->as.loop.condition, "The condition of a for", "", "");
    bool never_ends = loop_body(c, node, &ways);
    c->scope        = outer;
    return never_ends;
}

/* Checks a statement that isn't an expression. Returns whether the code after it can't be reached. */
static bool statement(Checker* c, const Node* node) {
    switch (node->type) {
    case NODE_RETURN:
        return_statement(c, node);
        return true;
    case NODE_BREAK:
        break_statement(c);
        return true;
    case NODE_CONTINUE:
        return true;
    case NODE_WHILE:
        return while_statement(c, node);
    case NODE_FOR:
        return for_statement(c, node);
    case NODE_FOR_IN:       for_in_statement(c, node);     break;
    case NODE_DEF_VARIABLE: variable_declaration(c, node); break;
    case NODE_DEF_FUNCTION: function_declaration(c, node); break;
    case NODE_DEF_METHOD:   method_declaration(c, node);   break;
    case NODE_STRUCT:
    case NODE_ENUM:         type_declaration(c, node);     break;
    case NODE_USE: break; /* see add_used() */
    default:
        cannot_check(c, node);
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
    type_name->scope           = new_scope(c, c->scope);
    type_name->next            = c->scope->type_names;
    c->scope->type_names       = type_name;
    if (built_in_type(&node->as.name) != NULL)
        report_token(c, &node->as.name, "%N is a built-in type, so this needs another name", &node->as.name);
    add_type_parameters(c, type_name->scope, &node->as.name, &node->as.type_parameters, false);

    bool      is_enum = node->type == NODE_ENUM;
    int       count   = node->as.parts.count;
    TypeInfo* info    = POOL_NEW(&c->pool, TypeInfo);
    Type*     type    = POOL_NEW(&c->pool, Type);
    info->name        = node->as.name;
    info->node        = node;
    info->scope       = type_name->scope;
    info->defaults    = (Code){.start = node->start};
    info->module      = c->module;
    info->is_in_block = c->scope != &c->globals;
    if (c->module != NULL) info->naming = (Naming){.module = &c->module->name, .is_private = !node->is_pub};
    info->type        = type;
    type->kind        = is_enum ? TYPE_ENUM : TYPE_STRUCT;
    type->as.declared.info  = info;
    type->as.declared.name  = info->name;
    type->as.declared.naming = &info->naming;
    type->as.declared.level = c->scope->enum_level;
    type->as.declared.arguments      = type_name->scope->parameters;
    type->as.declared.argument_count = type_name->scope->parameter_count;
    if (is_enum) {
        type->as.declared.variants      = POOL_ARRAY(&c->pool, Variant, count);
        type->as.declared.variant_count = count;
    } else {
        info->fields      = POOL_ARRAY(&c->pool, Field, count);
        info->field_count = count;
    }
    info->itself       = POOL_NEW(&c->pool, Type);
    *info->itself      = *type;
    info->itself->kind = is_enum ? TYPE_ENUM_ITSELF : TYPE_STRUCT_ITSELF;
    type_name->info    = info;
    type_name->type    = type;
    note(c, &node->as.name, NOTE_INFO, info, NULL);
}

/* Finds the types of what the variants of an enum hold. */
static void collect_variants(Checker* c, const TypeName* type_name) {
    Type*    type    = type_name->info->type;
    Scope*   scope   = c->scope;
    Variant* variant = type->as.declared.variants;
    c->scope         = type_name->info->scope;
    for (const Node* node = type_name->node->as.parts.first; node != NULL; node = node->next, variant++) {
        *variant = (Variant){.name = node->as.name, .node = node, .type = type, .count = node->as.parts.count};
        note(c, &variant->name, NOTE_VARIANT, variant, NULL);
        variant->values = POOL_ARRAY(&c->pool, Type*, variant->count);
        int i           = 0;
        for (const Node* part = node->as.parts.first; part != NULL; part = part->next, i++) {
            const Token* name  = &part->as.name;
            variant->values[i] = simple_type(TYPE_ERROR);
            if (part->as.annotation != NULL) variant->values[i] = written_type(c, part->as.annotation);
            else report_token(c, name, "%N needs a type, as in %N: number", name, name);
        }
    }
    c->scope = scope;
}

/* Finds the written types of the fields of a struct. */
static void collect_fields(Checker* c, const TypeName* type_name) {
    TypeInfo* info  = type_name->info;
    Scope*      scope = c->scope;
    c->scope          = info->scope;
    int i             = 0;
    for (const Node* node = info->node->as.parts.first; node != NULL; node = node->next) {
        Field* field = &info->fields[i++];
        field->name  = node->as.name;
        field->node  = node;
        note(c, &field->name, NOTE_FIELD, field, NULL);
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

/* Finds the struct or enum that a method belongs to, or reports a mistake and returns NULL. */
static TypeName* type_of_method(Checker* c, const Node* node) {
    const Token* name      = &node->as.method.type;
    TypeName*    type_name = find_type_name(c, name);
    if (type_name != NULL && type_name->info == NULL) {
        report_token(c, name, "%N is a type parameter, so it can't have methods", name);
        return NULL;
    }
    if (type_name != NULL && type_name->info->module != c->module) {
        report_token(c, name, "Methods of %N can only be added in its file, which is %s", name, type_name->info->module->name.path);
        return NULL;
    }
    type_name = find_type_name_in(c->scope, name);
    if (type_name != NULL && (!in_this_program(c, type_name->node->start) || type_name->node->start < node->start)) return type_name;
    if (type_name != NULL) {
        report_token(c, name, "%N is only defined on line %d, and its methods have to come after that",
                     name, type_name->name.line);
        return NULL;
    }
    type_name = find_type_name(c, name);
    const Variable* variable = find_variable(c, name);
    if (type_name == NULL && variable != NULL && variable->type != NULL && is_kind(variable->type, TYPE_MODULE_ITSELF))
        report_token(c, name, "%N is a module, so its functions can only be defined in its file, which is %s", name,
                     settled(variable->type)->as.module->name.path);
    else if (type_name == NULL)
        report_token(c, name, "There is no struct called %N", name);
    else
        report_token(c, name, is_enum(type_name->info)
                                  ? "Methods of %N have to be in the same block as the enum, which is %s"
                                  : "Methods of %N have to be in the same block as the struct, which is %s",
                     name, where_defined(c, &type_name->name));
    return NULL;
}

static void collect_method(Checker* c, const Node* node) {
    const Token* name      = &node->as.method.name;
    TypeName*    type_name = type_of_method(c, node);
    TypeInfo*    info      = type_name != NULL ? type_name->info : NULL;
    if (info != NULL && !in_this_program(c, info->name.start)) extend_earlier(c, info);
    Function*    method    = prepare_function(c, node->as.method.function, name,
                                          type_name != NULL ? type_name->scope : c->scope, info,
                                          info != NULL ? info->type : simple_type(TYPE_ERROR), NULL);
    method->declaration    = node;
    note(c, name, NOTE_METHOD, method, NULL);
    if (c->scope == &c->globals) method->code.global_method = method;
    method->next           = c->scope->methods;
    c->scope->methods      = method;
    if (info == NULL) return;

    const Function* other = find_method(info, name);
    if (find_field(info, name) != NULL) {
        report_token(c, name, "%N already has a field called %N", &info->name, name);
    } else if (find_variant(info->type, name) != NULL) {
        report_token(c, name, "%N already has a variant called %N", &info->name, name);
    } else if (other != NULL) {
        report_token(c, name, "%N already has a method called %N, %s", &info->name, name, where_defined(c, &other->name));
    } else {
        method->next_method = info->methods;
        method->position    = info->method_count++;
        info->methods       = method;
        ((Node*)node)->as.method.place = place_of_method(method);
    }
}

/* Takes away what a name meant in an earlier line of the REPL. The code of that line goes on using it. */
void replace_earlier(Checker* c, const Token* name) {
    for (Variable** link = &c->globals.variables; *link != NULL; link = &(*link)->next) {
        if (in_this_program(c, (*link)->name.start) || !identifiers_equal(&(*link)->name, name)) continue;
        show_names(c, false); /* it can be the name of a module, or from one */
        *link = (*link)->next;
        show_names(c, true);
        break;
    }
    for (TypeName** link = &c->globals.type_names; *link != NULL; link = &(*link)->next) {
        TypeName* type_name = *link;
        if (in_this_program(c, type_name->name.start) || !identifiers_equal(&type_name->name, name)) continue;
        if (type_name->info->module == c->module) type_name->info->naming.is_replaced = true;
        if (type_name == c->earlier_types) c->earlier_types = type_name->next;
        *link = type_name->next;
        break;
    }
}

/* The first struct, enum or type parameter of the current scope that isn't new. */
static const TypeName* end_of_new_types(const Checker* c) { return c->scope == &c->globals ? c->earlier_types : NULL; }

/* Finds the types of what the statements of the current scope define, as far as they are written. */
static void collect(Checker* c, const Node* node) {
    bool is_global  = c->scope == &c->globals;
    c->scope->block = node;
    for (const Node* part = node->as.parts.first; part != NULL; part = part->next) {
        if (part->type == NODE_ENUM) c->scope->enum_level = c->scope->level;
    }
    for (const Node* part = node->as.parts.first; part != NULL; part = part->next) {
        bool is_type = part->type == NODE_STRUCT || part->type == NODE_ENUM;
        if (is_global && defines_name(part)) add_global(c, &part->as.name, part);
        if (is_type) collect_type_name(c, part);
    }
    const TypeName* end = end_of_new_types(c);
    for (const TypeName* type_name = c->scope->type_names; type_name != end; type_name = type_name->next) {
        if (type_name->info == NULL) continue; /* a type parameter of the function with this block */
        check_type_name(c, type_name);
        check_parameter_names(c, type_name->scope);
        if (is_enum(type_name->info)) collect_variants(c, type_name);
        else                          collect_fields(c, type_name);
        if (is_global) find_declared(c->globals.variables, type_name->node)->type = type_name->info->itself;
    }
    for (const Node* part = node->as.parts.first; part != NULL; part = part->next) {
        if (part->type == NODE_DEF_METHOD) collect_method(c, part);
        if (!is_global) continue;
        if (part->type == NODE_DEF_FUNCTION) {
            Function* function = prepare_function(c, part->as.value, &part->as.name, c->scope, NULL, NULL, NULL);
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

/* Reports the type parameters of structs and enums in the current scope that nothing uses. */
static void check_types_used(Checker* c) {
    const TypeName* end = end_of_new_types(c);
    for (const TypeName* type_name = c->scope->type_names; type_name != end; type_name = type_name->next) {
        if (type_name->info != NULL) check_used_in_type(c, type_name->info);
    }
}

/*
 * Checks the statements of a block in the current scope. Returns the type of its
 * value, which is that of the last expression if no ';' ends it.
 */
Type* statements(Checker* c, const Node* node, const Want* want) {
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
        if (gives_value) {
            check_types_used(c);
            return ends ? simple_type(TYPE_NEVER) : type;
        }
    }
    check_types_used(c);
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
Type* block(Checker* c, const Node* node, const Want* want) {
    Scope* outer = c->scope;
    c->scope     = new_scope(c, outer);
    Type* type   = statements(c, node, want);
    c->scope     = outer;
    if (!is_value_type(type)) return type;
    const Type* leaving = leaves_block(type, outer->level, NULL, NULL);
    return leaving == NULL ? type : report_leaving(c, end_of_block(node), leaving);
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
    if (code->reached_in == c->program) return;
    code->reached_in = c->program;
    Code** list      = &search->pending;
    if (in_this_program(c, code->start) && code->start >= search->call->end) {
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
    if (c->globals.methods == NULL || !in_this_program(c, c->globals.methods->name.start)) return;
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
            waiting->reached_in = 0;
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

void checker_watch(Checker* c, const Reporter* reporter, struct Index* index) {
    c->reporter = reporter;
    c->index    = index;
}

Checker* checker_new(Heap* heap, bool is_repl) {
    Checker* c       = ALLOCATE(heap, Checker, 1);
    *c               = (Checker){.heap = heap, .is_repl = is_repl};
    c->types.pool    = &c->pool;
    c->globals.outer = &c->built_ins;
    c->scope         = &c->globals;
    pool_init(&c->pool, heap);
    flow_init(&c->flow, heap, &c->pool);
    add_built_in(c, "print", BUILT_IN_PRINT);
    add_built_in(c, "push",  BUILT_IN_PUSH);
    add_built_in(c, "len",   BUILT_IN_LEN);
    add_built_in(c, "has",   BUILT_IN_HAS);
    return c;
}

void checker_free(Checker* c) {
    type_error_list_free(c->heap, &c->errors);
    flow_free(&c->flow);
    FREE_ARRAY(c->heap, TopLevelCall, c->calls, c->call_capacity);
    pool_free(&c->pool);
    FREE_ARRAY(c->heap, Checker, c, 1);
}

/* Forgets what the last program had only for itself, and adds the names that this one gets from others. */
static void start_program(Checker* c, const Program* program) {
    type_error_list_free(c->heap, &c->errors);
    c->program++;
    c->source              = program->source;
    c->source_end          = program->source + strlen(program->source);
    c->types.first_unknown = NULL;
    c->types.last_unknown  = NULL;
    c->first_key_check     = NULL;
    c->last_key_check      = NULL;
    c->call_count          = 0;
    flow_start(&c->flow, program->tree, c->is_repl && c->module == NULL);
    add_used(c, program->tree);
    c->earlier_types       = c->globals.type_names;
    show_names(c, true);
}

bool checker_add(Checker* c, const Program* program) {
    if (program->module != NO_MODULE) enter_module(c, program);
    if (c->index != NULL) index_start(c->index, program->source, program->path);
    start_program(c, program);
    statements(c, program->tree, &DROP);
    check_unknown(c);
    check_keys(c);
    check_extended(c);
    check_early_calls(c);
    if (c->module != NULL) check_pub(c, program->tree);
    complete_messages(c);
    type_error_list_print(&c->errors, program->source, program->path, c->reporter);
    if (c->module != NULL) leave_module(c);
    return c->errors.count == 0;
}
