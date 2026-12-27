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

static bool check_pattern(Checker* c, const Node* node, Type* type);

/* `Enum.Variant` or `Enum.Variant(...)`. */
static bool check_variant_pattern(Checker* c, const Node* node, Type* type) {
    const Token*   enum_name = &node->as.pattern.before;
    const Token*   name      = &node->as.pattern.name;
    Variable*      variable  = existing_variable(c, enum_name);
    Type*          itself    = variable != NULL ? settled(type_of_variable(c, variable)) : simple_type(TYPE_ERROR);
    const Variant* variant   = NULL;
    int            count     = node->as.pattern.parts.count;
    bool           correct   = false;
    if (itself->kind == TYPE_ENUM_ITSELF) {
        TypeInfo* info = itself->as.declared.info;
        variant        = find_variant(info->type, name);
        if (variant == NULL) {
            report_token(c, name, "%N has no variant called %N", &info->name, name);
        } else if (!is_lost(type) && without_nil(type) != info->type) {
            wrong_pattern(c, node, info->type, type);
        } else if (count != variant->count) {
            Text text = {.pool = &c->pool};
            add_variant(&text, info, variant);
            add_text(&text, ", but this pattern has %d", count);
            report_text(c, node->start, node->length, &text);
        } else {
            correct = !is_lost(type);
        }
    } else if (!is_lost(itself)) {
        report_token(c, enum_name, "%N isn't an enum, so it has no variants", enum_name);
    }

    int i = 0;
    for (const Node* part = node->as.pattern.parts.first; part != NULL; part = part->next, i++) {
        Type* value = variant != NULL && i < variant->count ? variant->values[i] : simple_type(TYPE_ERROR);
        correct     = check_pattern(c, part, value) && correct;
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
        if (kind == TYPE_NIL) {
            if (can_be_nil(type)) return true;
            report(c, node, "The value here is %T and can never be nil, so this pattern never fits", type);
            return false;
        }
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
    if (node->type != NODE_VARIANT_PATTERN) return;
    Type*          values  = without_nil(type);
    const Variant* variant = values->kind == TYPE_ENUM ? find_variant(values, &node->as.pattern.name) : NULL;
    int            i       = 0;
    for (const Node* part = node->as.pattern.parts.first; part != NULL; part = part->next, i++) {
        Type* value = variant != NULL && i < variant->count ? variant->values[i] : simple_type(TYPE_ERROR);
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
    cases_init(&cases, c->heap, &c->pool, type);
    cases_init(&others, c->heap, &c->pool, type);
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
