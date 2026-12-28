#include "check_parts.h"
#include <string.h>

/* ── Patterns ── */

/* A pattern for values of type `wanted` that can't fit one of type `type`. */
static bool wrong_pattern(Checker* c, const Node* node, Type* wanted, Type* type) {
    Text expected = {.pool = &c->pool};
    Text actual   = {.pool = &c->pool};
    describe_type(&expected, wanted, false);
    describe_type(&actual, type, false);
    if (strcmp(expected.chars, actual.chars) == 0) { /* two enums with the same name */
        expected.length = actual.length = 0;
        describe_type(&expected, wanted, true);
        describe_type(&actual, type, true);
    }
    report(c, node, "This pattern is for %s, but the value here is %s", expected.chars, actual.chars);
    return false;
}

/* A pattern for a value of a type parameter's type, about which nothing is known. */
static bool wrong_for_parameter(Checker* c, const Node* node, Type* type) {
    const Token* name = &without_nil(type)->as.parameter.name;
    report(c, node, "%N can be any type here, so only a name, _ or nil can be a pattern for it", name);
    return false;
}

/* A pattern for a struct or enum that a running program can't tell from the same one with other types inside. */
static bool wrong_inside(Checker* c, const Node* node, const TypeInfo* info) {
    report(c, node, "A running program can't tell the types of what is inside %s%N, because it has type parameters. "
                    "Put it in a variant of an enum of your own, and match that", is_enum(info) ? "the enum " : "the struct ", shown(c, info));
    return false;
}

static bool check_pattern(Checker* c, const Node* node, Type* type);

/* Keeps the type of the values that a pattern can fit, for cases.c. */
static void set_fits(const Node* node, Type* type) { ((Node*)node)->as.pattern.fits = type; }

/* `name: type`. */
static bool check_type_pattern(Checker* c, const Node* node, Type* type) {
    const Token* name     = &node->as.pattern.type->as.name;
    const Token* module   = &node->as.pattern.type->as.module;
    Type*        its_type = module->length > 0 ? NULL : built_in_type(name);
    if (module->length > 0) {
        const TypeInfo* info = type_in_module(c, module, name);
        if (info == NULL) return false;
        if (info->scope->parameter_count > 0) return wrong_inside(c, node, info);
        its_type = info->type;
    } else if (its_type == NULL) {
        const TypeName* type_name = find_type_name(c, name);
        if (type_name != NULL && type_name->info == NULL) {
            report_token(c, name, "%N can be any type here, so a running program can't tell which values are of this type", name);
            return false;
        }
        const Variable* variable = existing_variable(c, name);
        Type* itself = variable != NULL && variable->type != NULL ? settled(variable->type) : NULL;
        if (variable == NULL) return false;
        if (itself == NULL || (itself->kind != TYPE_STRUCT_ITSELF && itself->kind != TYPE_ENUM_ITSELF)) {
            if (!variable->ambiguous) report_token(c, name, "%N isn't a struct or an enum, so it can't be the type of a pattern", name);
            return false;
        }
        const TypeInfo* info = itself->as.declared.info;
        if (info->scope->parameter_count > 0) return wrong_inside(c, node, info);
        its_type = info->type;
    }
    set_fits(node, its_type);
    if (is_lost(type)) return false;
    if (type->kind == TYPE_ANY) return true;
    if (is_kind(without_nil(type), TYPE_PARAMETER)) return wrong_for_parameter(c, node, type);
    return same_type(without_nil(type), its_type) || wrong_pattern(c, node, its_type, type);
}

/* The type of what a pattern with a variant finds at a position in a value of type `type`. */
static Type* value_in_pattern(Checker* c, const Node* node, Type* type, const Variant* variant, int position) {
    return value_of_variant(&c->types, is_kind(type, TYPE_ANY) ? node->as.pattern.fits : type, variant, position);
}

/* What the name in front of a variant in a pattern stands for, or an error after reporting one. */
static Type* type_before_variant(Checker* c, const Node* node) {
    const Token* name   = &node->as.pattern.before;
    const Token* module = &node->as.pattern.module;
    if (module->length > 0) {
        const TypeInfo* info = type_in_module(c, module, name);
        return info != NULL ? info->itself : simple_type(TYPE_ERROR);
    }
    Variable* variable = existing_variable(c, name);
    return variable != NULL ? settled(type_of_variable(c, variable)) : simple_type(TYPE_ERROR);
}

/* `Enum.Variant` or `Enum.Variant(...)`. */
static bool check_variant_pattern(Checker* c, const Node* node, Type* type) {
    const Token*   enum_name = &node->as.pattern.before;
    const Token*   name      = &node->as.pattern.name;
    Type*          itself    = type_before_variant(c, node);
    const Variant* variant   = NULL;
    int            count     = node->as.pattern.parts.count;
    bool           correct   = false;
    note(c, name, NOTE_PATTERN_MEMBER, NULL, itself);
    if (itself->kind == TYPE_ENUM_ITSELF) {
        TypeInfo* info = itself->as.declared.info;
        variant        = find_variant(info->type, name);
        if (variant != NULL) note(c, name, NOTE_VARIANT, variant, NULL);
        if (variant == NULL) {
            report_token(c, name, "%N has no variant called %N", shown(c, info), name);
        } else if (is_kind(without_nil(type), TYPE_PARAMETER)) {
            wrong_for_parameter(c, node, type);
        } else if (type->kind == TYPE_ANY && info->scope->parameter_count > 0) {
            wrong_inside(c, node, info);
        } else if (!is_lost(type) && type->kind != TYPE_ANY &&
                   (without_nil(type)->kind != TYPE_ENUM || without_nil(type)->as.declared.info != info)) {
            wrong_pattern(c, node, info->type, type);
        } else if (count != variant->count) {
            Text text = {.pool = &c->pool};
            add_variant(&text, info, variant);
            add_text(&text, ", but this pattern has %d", count);
            report_text(c, node->start, node->length, &text);
        } else {
            correct = !is_lost(type);
            set_fits(node, info->type);
        }
    } else if (itself->kind == TYPE_MODULE_ITSELF) {
        report_token(c, enum_name, "%N is a module, so the name of the enum has to come after it, as in %N.Name.%N", enum_name, enum_name, name);
    } else if (!is_lost(itself)) {
        report_token(c, enum_name, "%N isn't an enum, so it has no variants", enum_name);
    }

    int i = 0;
    for (const Node* part = node->as.pattern.parts.first; part != NULL; part = part->next, i++) {
        Type* value = simple_type(TYPE_ERROR);
        if (node->as.pattern.fits != NULL && i < variant->count) value = value_in_pattern(c, node, type, variant, i);
        correct = check_pattern(c, part, value) && correct;
    }
    return correct;
}

/*
 * Checks that a pattern can fit a value of type `type`. Returns whether the pattern
 * can be compared with others, which needs both to be without a mistake.
 */
static bool check_pattern(Checker* c, const Node* node, Type* type) {
    type = settled(type);
    switch (node->type) {
    case NODE_VARIANT_PATTERN:
        return check_variant_pattern(c, node, type);
    case NODE_TYPE_PATTERN:
        return check_type_pattern(c, node, type);
    case NODE_EITHER_PATTERN: {
        bool correct = true;
        for (const Node* part = node->as.pattern.parts.first; part != NULL; part = part->next)
            correct = check_pattern(c, part, type) && correct;
        return correct;
    }
    case NODE_RANGE_PATTERN:
    case NODE_VALUE_PATTERN: {
        bool        is_range = node->type == NODE_RANGE_PATTERN;
        const Node* value    = node->as.pattern.low;
        TypeKind    kind     = is_range || value->type == NODE_NUMBER ? TYPE_NUMBER
                             : value->type == NODE_STRING             ? TYPE_STRING
                             : value->as.op == TokenNil               ? TYPE_NIL : TYPE_BOOL;
        if (is_range && is_empty_range(node)) {
            report(c, node, "No number is in this range");
            return false;
        }
        if (is_lost(type)) return false;
        if (type->kind == TYPE_ANY) return true;
        if (kind == TYPE_NIL) {
            if (can_be_nil(type) || type->kind == TYPE_PARAMETER) return true;
            report(c, node, "The value here is %T and can never be nil, so this pattern never fits", type);
            return false;
        }
        if (is_kind(without_nil(type), TYPE_PARAMETER)) return wrong_for_parameter(c, node, type);
        return without_nil(type)->kind == kind || wrong_pattern(c, node, simple_type(kind), type);
    }
    default:
        return true;
    }
}

/*
 * Adds the names in a pattern to the scope of its arm. `cases` has the patterns of the
 * arms above, or is NULL after a mistake.
 */
static void add_names(Checker* c, const Node* arm_pattern, const Node* node, Type* type, Cases* cases) {
    type = settled(type);
    if (node->type == NODE_NAME_PATTERN) {
        if (type->kind == TYPE_OPTIONAL && cases != NULL && !cases_reach(cases, arm_pattern, node)) type = without_nil(type);
        add_variable(c, c->scope, &node->as.pattern.name, kept(type));
    }
    if (node->type == NODE_TYPE_PATTERN && !is_underscore(&node->as.pattern.name))
        add_variable(c, c->scope, &node->as.pattern.name, node->as.pattern.fits != NULL ? node->as.pattern.fits : simple_type(TYPE_ERROR));
    if (node->type != NODE_VARIANT_PATTERN) return;
    Type*          fits    = node->as.pattern.fits;
    const Variant* variant = fits != NULL ? find_variant(fits, &node->as.pattern.name) : NULL;
    int            i       = 0;
    for (const Node* part = node->as.pattern.parts.first; part != NULL; part = part->next, i++) {
        Type* value = variant != NULL && i < variant->count ? value_in_pattern(c, node, type, variant, i) : simple_type(TYPE_ERROR);
        add_names(c, arm_pattern, part, value, cases);
    }
}

/* Whether a pattern itself fits nil. */
static bool fits_nil(const Node* node) {
    if (node->type == NODE_ANY_PATTERN || node->type == NODE_NAME_PATTERN) return true;
    if (node->type == NODE_VALUE_PATTERN)
        return node->as.pattern.low->type == NODE_LITERAL && node->as.pattern.low->as.op == TokenNil;
    if (node->type != NODE_EITHER_PATTERN) return false;
    for (const Node* part = node->as.pattern.parts.first; part != NULL; part = part->next) {
        if (fits_nil(part)) return true;
    }
    return false;
}

static void report_missing(Checker* c, const Node* node, Cases* cases) {
    Token word    = {.start = node->start, .length = 5};
    Text  example = {.pool = &c->pool};
    if (!cases_missing(cases, &example)) return;
    TypeKind kind = without_nil(cases->type)->kind;
    if (cases->gave_up)
        report_token(c, &word, "This match has too many cases inside each other to tell whether it covers them all. "
                               "Put a _ or a name at the end");
    else if (strcmp(example.chars, "_") == 0)
        report_token(c, &word, "This match doesn't cover every %s. Put a _ or a name at the end",
                     kind == TYPE_NUMBER ? "number" : kind == TYPE_STRING ? "string" : "value");
    else
        report_token(c, &word, "This match doesn't cover %s", example.chars);
}

/* ── match ── */

Type* match_expression(Checker* c, const Node* node, const Want* want) {
    Flow*       flow     = &c->flow;
    const Node* subject  = without_brackets(node->as.value);
    Type*       type     = settled(expression(c, node->as.value, &ANY_VALUE));
    if (type->kind == TYPE_UNKNOWN) type = report_unknown(c, node->as.value, type);

    /* A variable that is known not to be nil here can still have an arm for nil. */
    Type* declared = is_lost(type) ? NULL : declared_optional(c, subject);
    bool  is_known = declared != NULL && type->kind != TYPE_OPTIONAL;
    if (is_known) type = declared;
    Cases cases, others; /* the second has only the patterns of this match */
    cases_init(&cases, c->heap, &c->types, type);
    cases_init(&others, c->heap, &c->types, type);
    if (is_known) cases_add_nil(&cases);
    const Variable* variable = declared != NULL ? find_variable(c, &subject->as.name) : NULL;
    Tracked*        tracked  = variable != NULL ? variable->tracked : NULL;

    bool  can_compare = !is_lost(type);
    Sides sides       = new_sides(c, want);
    sides.each        = "Each arm of a match";
    sides.no_value    = "The first arm of this match gives nothing back, but this one gives %T";
    for (const Node* arm = node->as.parts.first; arm != NULL; arm = arm->next) {
        const Node* pattern = arm->as.arm.pattern;
        can_compare         = check_pattern(c, pattern, type) && can_compare;
        if (can_compare && !cases_reach(is_known ? &others : &cases, pattern, NULL))
            report(c, pattern, "The arms above already cover this, so this arm is never used");

        Scope* outer = c->scope;
        int    mark  = flow_mark(flow);
        c->scope     = new_scope(c, outer);
        add_names(c, pattern, pattern, type, can_compare ? &cases : NULL);
        if (tracked != NULL && can_compare && !(fits_nil(pattern) && cases_reach(&cases, pattern, pattern)) &&
            !flow_changes(flow, tracked, node->start, arm->start))
            flow_set(flow, tracked, true);

        Outcome failed = {0}; /* what is known if the pattern fits, but not the condition */
        if (arm->as.arm.condition != NULL) {
            Ways ways  = condition(c, arm->as.arm.condition, "The condition of an arm", "if ", "");
            int  before = flow_mark(flow);
            flow_apply(flow, &ways.no);
            failed         = flow_since(flow, mark);
            failed.reached = true;
            flow_undo(flow, before);
            flow_apply(flow, &ways.yes);
        } else if (can_compare) {
            cases_add(&cases, pattern);
            cases_add(&others, pattern);
        }
        check_side(c, &sides, arm->as.arm.value);
        c->scope = outer;

        flow_undo(flow, mark);
        /* The next arm is only reached if the condition was false, or if the pattern didn't fit. */
        bool    fits_all = pattern->type == NODE_ANY_PATTERN || pattern->type == NODE_NAME_PATTERN;
        Outcome no_fit   = {.reached = !fits_all};
        Outcome next     = flow_join(flow, &no_fit, &failed);
        flow_apply(flow, &next);
    }

    const Node* last = node->as.parts.last;
    if (can_compare && (last == NULL || !arm_fits_all(last))) report_missing(c, node, &cases);
    cases_free(&cases);
    cases_free(&others);
    return finish_sides(c, node, &sides, want);
}
