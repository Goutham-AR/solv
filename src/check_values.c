#include "check_parts.h"
#include <string.h>

/* ── Lists and maps ── */

/* What the elements, keys or values of a list or map have in common. */
typedef struct {
    const char* what;
    Type*       type;       /* that of the ones so far, without nil. NULL if there is none. */
    bool        is_known;   /* it comes from outside of the list or map */
    bool        can_be_nil; /* although `type` doesn't say so */
} Elements;

static Elements elements(const char* what, Type* known) {
    if (known != NULL && is_kind(known, TYPE_UNKNOWN)) known = NULL; /* these can tell more if one is nil */
    return (Elements){.what = what, .type = known, .is_known = known != NULL};
}

static void element(Checker* c, const Node* node, Elements* all) {
    Want want = {.use = NEEDED, .type = all->type, .what = all->what};
    if (all->type != NULL && !all->is_known) {
        want.or_nil = true;
        want.like   = ", like the first one";
        if (is_kind(all->type, TYPE_ERROR)) want.type = NULL; /* the first one had a mistake */
    }
    Type* found = settled(expression(c, node, &want));
    if (all->is_known) return;
    if (can_be_nil(found)) all->can_be_nil = true;
    if (want.type == NULL && found->kind != TYPE_NIL) all->type = kept(without_nil(found));
}

/* The type of all of them, for a list or map that isn't empty. */
static Type* type_of_elements(Checker* c, const Node* node, const Elements* all) {
    Type* type = settled(or_nil(c, all->type != NULL ? all->type : simple_type(TYPE_NEVER), all->can_be_nil));
    if (type->kind != TYPE_NIL) return type;
    bool is_list = node->type == NODE_LIST;
    report(c, node, "Nothing tells what this %s can hold besides nil. Write its type, as in %s", is_list ? "list" : "map",
           is_list ? "def names: [string?] = [nil]" : "def ages: {string: number?} = {\"Bo\": nil}");
    return simple_type(TYPE_ERROR);
}

Type* list_value(Checker* c, const Node* node, const Want* want) {
    Type*    known = want->type != NULL ? without_nil(want->type) : NULL;
    Elements all   = elements("Each element of this list",
                              known != NULL && known->kind == TYPE_LIST ? known->as.collection.element
                              : known != NULL && known->kind == TYPE_ERROR ? known : NULL);
    for (const Node* part = node->as.parts.first; part != NULL; part = part->next) element(c, part, &all);
    if (node->as.parts.count > 0) return list_type(&c->types, type_of_elements(c, node, &all));
    return list_type(&c->types, all.type != NULL ? all.type : unknown_type(&c->types, node, c->scope->level));
}

Type* map_value(Checker* c, const Node* node, const Want* want) {
    Type*    known    = want->type != NULL ? without_nil(want->type) : NULL;
    bool     is_map   = known != NULL && known->kind == TYPE_MAP;
    Type*    any      = known != NULL && known->kind == TYPE_ERROR ? known : NULL;
    Elements keys     = elements("Each key of this map", is_map ? known->as.collection.key : any);
    Elements values   = elements("Each value of this map", is_map ? known->as.collection.element : any);
    for (const Node* entry = node->as.parts.first; entry != NULL; entry = entry->next) {
        element(c, entry->as.key, &keys);
        if (keys.can_be_nil) {
            report(c, entry->as.key, "A map key must be a string, a number or a bool, but this can be nil");
            keys.type       = simple_type(TYPE_ERROR);
            keys.can_be_nil = false;
        } else if (!fits_as_key(keys.type)) {
            report(c, entry->as.key, "A map key must be a string, a number or a bool, but this is %H", keys.type);
            keys.type = simple_type(TYPE_ERROR);
        }
        element(c, entry->as.value, &values);
    }
    if (keys.type == NULL) {
        keys.type = unknown_type(&c->types, node, c->scope->level);
        fits_as_key(keys.type);
    }
    if (node->as.parts.count > 0) return map_type(&c->types, keys.type, type_of_elements(c, node, &values));
    if (values.type == NULL) values.type = unknown_type(&c->types, node, c->scope->level);
    return map_type(&c->types, keys.type, values.type);
}

/* The key in `left[key]`. Returns the type of the element. */
Type* index_value(Checker* c, const Node* node, Type* left) {
    left      = never_nil(c, node->left, finish(c, node->left, left, &ANY_VALUE), "using '[ ]'", NULL);
    Want want = anything();
    if (left->kind == TYPE_LIST || left->kind == TYPE_MAP) {
        want.type = left->kind == TYPE_LIST ? simple_type(TYPE_NUMBER) : left->as.collection.key;
        want.what = left->kind == TYPE_LIST ? "A position in a list" : "A key of this map";
        expression(c, node->as.key, &want);
        return left->as.collection.element;
    }
    if (left->kind == TYPE_UNKNOWN) report_unknown(c, node->left, left);
    else if (!is_lost(left))        report(c, node->left, "Only lists and maps have elements, but this is %H", left);
    expression(c, node->as.key, &want);
    return simple_type(TYPE_ERROR);
}

Type* set_index(Checker* c, const Node* node, Type* left) {
    bool  is_map = is_kind(left, TYPE_MAP);
    Type* type   = index_value(c, node, left);
    Want  want   = {.use = NEEDED, .type = type, .what = is_map ? "A value of this map" : "An element of this list"};
    Type* value  = expression(c, node->as.value, &want);
    has_effect(c, node);
    return type_after(type, value);
}

/* ── Conditions ── */

static Type* ways(Checker* c, const Node* node, const Want* want, Ways* result);

/* `before` and `after` are what is around it in the source. */
Ways condition(Checker* c, const Node* node, const char* what, const char* before, const char* after) {
    Want want = {.use = NEEDED, .type = simple_type(TYPE_BOOL), .what = what, .before = before, .after = after};
    Ways result;
    ways(c, node, &want, &result);
    return result;
}

/* Goes on with the code that only runs after one result of a condition. */
void goes_on(Checker* c, Outcome* result, Outcome* other) {
    flow_apply(&c->flow, result);
    flow_drop(&c->flow, other);
}

/* ── Operators ── */

static Token operator_name(TokenType op) {
    const char* text = "";
    switch (op) {
    case TokenPlus:         text = "+";  break;
    case TokenMinus:        text = "-";  break;
    case TokenStar:         text = "*";  break;
    case TokenPercent:      text = "%";  break;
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
    Token       plus  = operator_name(TokenPlus);
    Want        right = {.use = NEEDED, .wording = COMPARE, .what = rule, .name = &plus};
    left              = never_nil(c, node->left, finish(c, node->left, left, &ANY_VALUE), "using '%N'", &plus);
    if (left->kind == TYPE_NUMBER || left->kind == TYPE_STRING) {
        right.type = left;
        return is_lost(expression(c, node->as.value, &right)) ? simple_type(TYPE_ERROR) : left;
    }
    if (left->kind == TYPE_UNKNOWN) {
        Type* type = never_nil(c, node->as.value, expression(c, node->as.value, &ANY_VALUE), "using '%N'", &plus);
        left       = settled(left);
        if (type->kind == TYPE_UNKNOWN) return report_unknown(c, node->left, left);
        if (type->kind == TYPE_NUMBER || type->kind == TYPE_STRING) {
            Want same = {.use = NEEDED, .type = type, .wording = RULE, .what = rule, .name = &plus};
            return kept(finish(c, node->left, left, &same));
        }
        if (is_lost(type)) quiet(left);
        else               report(c, node->as.value, "%s, but this is %H", rule, type);
        return simple_type(TYPE_ERROR);
    }
    if (!is_lost(left)) report(c, node->left, "%s, but this is %H", rule, left);
    right = anything();
    expression(c, node->as.value, &right);
    return simple_type(TYPE_ERROR);
}

/* `left == right` or `left != right`. */
static Type* equality(Checker* c, const Node* node, Type* left, const Token* name) {
    const Node* other = node->as.value;
    left              = settled(kept(finish(c, node->left, left, &ANY_VALUE)));
    Want right = {.use = NEEDED, .type = left, .or_nil = true, .or_any = true, .wording = COMPARE,
                  .what = "'%N' compares two values of the same type", .name = name};
    if (left->kind == TYPE_NIL) right.type = NULL;
    Type* type = settled(expression(c, other, &right));
    left       = settled(left);
    if (is_lost(left) || is_lost(type)) return simple_type(TYPE_ERROR);

    bool        left_is_nil = left->kind == TYPE_NIL;
    const Node* checked     = left_is_nil ? other : node->left;
    Type*       its_type    = left_is_nil ? type : left;
    if (!left_is_nil && type->kind != TYPE_NIL) return simple_type(TYPE_BOOL);
    if (its_type->kind == TYPE_UNKNOWN) return report_unknown(c, checked, its_type);
    if (its_type->kind == TYPE_PARAMETER || its_type->kind == TYPE_ANY) return simple_type(TYPE_BOOL);
    if (could_be_nil(c, checked, its_type)) return simple_type(TYPE_BOOL);
    report(c, checked, "This is %T and can never be nil, so there is no need to compare it with nil", its_type);
    return simple_type(TYPE_ERROR);
}

/* `left < right` and the like, where both are numbers or both are strings. */
static Type* comparison(Checker* c, const Node* node, Type* left, const Token* name) {
    const Node* other = node->as.value;
    Want        want  = {.use = NEEDED, .type = simple_type(TYPE_NUMBER), .wording = RULE, .name = name};
    Type*       right = NULL;
    if (is_kind(without_nil(left), TYPE_STRING)) {
        want.type = simple_type(TYPE_STRING);
        want.what = "'%N' needs two strings";
    } else if (is_kind(without_nil(left), TYPE_NUMBER)) {
        want.what = "'%N' needs two numbers";
    } else { /* only the right side can tell */
        want.what = "'%N' needs two numbers or two strings";
        right     = expression(c, other, &ANY_VALUE);
        if (is_kind(without_nil(right), TYPE_STRING)) want.type = simple_type(TYPE_STRING);
    }
    left  = finish(c, node->left, left, &want);
    right = right != NULL ? finish(c, other, right, &want) : expression(c, other, &want);
    return is_lost(left) || is_lost(right) ? simple_type(TYPE_ERROR) : simple_type(TYPE_BOOL);
}

Type* binary_operator(Checker* c, const Node* node, Type* left) {
    TokenType op   = node->as.op;
    Token     name = operator_name(op);
    if (op == TokenPlus) return addition(c, node, left);
    if (op == TokenEqualEqual || op == TokenNotEqual) return equality(c, node, left, &name);
    if (op != TokenMinus && op != TokenStar && op != TokenSlash && op != TokenPercent)
        return comparison(c, node, left, &name);
    Want  number = {.use = NEEDED, .type = simple_type(TYPE_NUMBER), .wording = RULE,
                    .what = "'%N' needs two numbers", .name = &name};
    left         = finish(c, node->left, left, &number);
    Type* right  = expression(c, node->as.value, &number);
    return is_lost(left) || is_lost(right) ? simple_type(TYPE_ERROR) : simple_type(TYPE_NUMBER);
}

Type* negative(Checker* c, const Node* node) {
    Token name = operator_name(TokenMinus);
    Want  want = {.use = NEEDED, .type = simple_type(TYPE_NUMBER), .wording = RULE, .what = "'-' needs a number", .name = &name};
    return is_lost(expression(c, node->as.value, &want)) ? simple_type(TYPE_ERROR) : simple_type(TYPE_NUMBER);
}

/* `!value` */
static Type* not(Checker* c, const Node* node, Ways* result) {
    Want want = {.use = NEEDED, .type = simple_type(TYPE_BOOL), .wording = RULE, .what = "'!' needs a bool",
                 .before = "", .after = "", .is_negated = true};
    Ways  value;
    Type* type = ways(c, node->as.value, &want, &value);
    *result    = (Ways){.yes = value.no, .no = value.yes};
    return is_lost(type) ? simple_type(TYPE_ERROR) : simple_type(TYPE_BOOL);
}

/*
 * What `or` gives if it isn't used with two bools: the value on the left, or the one
 * on the right if that is nil. (A false on the left also leads to the one on the right.)
 */
typedef struct {
    Type* type;        /* the T if there is a T? on the left, or else NULL */
    bool  can_be_nil;  /* the result so far */
    bool  may_go_on;   /* whether another `or` makes sense. Also true for a T? that is only known not to be nil here. */
} Alternatives;

/* All operands of a row of 'and' or 'or'. */
static Type* logical(Checker* c, const Node* node, Ways* result) {
    Flow*        flow     = &c->flow;
    bool         is_and   = node->type == NODE_AND;
    int          start    = flow_mark(flow);
    Outcome      stops    = {0}; /* after a part that makes the others superfluous */
    bool         goes_on  = true;
    bool         is_wrong = false;
    Alternatives either   = {0};
    const Want   both     = {.use = NEEDED, .type = simple_type(TYPE_BOOL), .wording = RULE, .before = "", .after = "",
                             .what = is_and ? "'and' needs a bool on both sides" : "'or' needs a bool on both sides"};
    for (const Node* part = node->as.parts.first; part != NULL; part = part->next) {
        bool is_first = part == node->as.parts.first;
        Want want     = both;
        if (is_first && !is_and) {
            NodeType type      = without_brackets(part)->type;
            want.is_left_of_or = true;
            if (type == NODE_IF || type == NODE_MATCH) want = ANY_VALUE; /* one side of it can be nil */
        } else if (either.type != NULL && !either.may_go_on) {
            report(c, part, "This is never used, because what is on the left of 'or' can't be nil");
            is_wrong = true;
            want     = anything();
        } else if (either.type != NULL) {
            want = (Want){.use = NEEDED, .type = either.type, .or_nil = true,
                          .what = "The right side of 'or'", .like = ", like the left one"};
        }

        Ways  after;
        Type* type = settled(ways(c, part, &want, &after));
        if (is_first && want.type == NULL && !could_be_nil(c, part, type)) type = settled(finish(c, part, type, &both));
        if (type->kind == TYPE_ERROR) is_wrong = true;

        Outcome* stop  = is_and ? &after.no : &after.yes;
        Outcome* go_on = is_and ? &after.yes : &after.no;
        int      mark  = flow_mark(flow);
        bool     can_stop = goes_on && stop->reached;
        goes_on           = goes_on && go_on->reached;
        flow_apply(flow, stop);
        Outcome stopped = flow_since(flow, start);
        stopped.reached = can_stop;
        flow_undo(flow, mark);
        stops = flow_join(flow, &stops, &stopped);
        flow_apply(flow, go_on);

        if (is_first && !is_and && type->kind != TYPE_NIL && could_be_nil(c, part, type)) {
            either = (Alternatives){.type = without_nil(type), .can_be_nil = true, .may_go_on = true};
        } else if (either.type != NULL) {
            either.can_be_nil = can_be_nil(type);
            either.may_go_on  = is_lost(type) || could_be_nil(c, part, type);
            if (!either.can_be_nil && is_kind(either.type, TYPE_BOOL)) either.type = NULL; /* from here on, both are bools */
        }
    }
    Outcome end = flow_take(flow, start);
    end.reached = goes_on;
    *result     = is_and ? (Ways){.yes = end, .no = stops} : (Ways){.yes = stops, .no = end};
    if (is_wrong) return simple_type(TYPE_ERROR);
    return either.type != NULL ? or_nil(c, either.type, either.can_be_nil) : simple_type(TYPE_BOOL);
}

/* The variable that `node` compares with nil, or NULL. */
static Tracked* checked_for_nil(const Checker* c, const Node* node) {
    if (node->type != NODE_BINARY || (node->as.op != TokenEqualEqual && node->as.op != TokenNotEqual)) return NULL;
    const Node* left  = without_brackets(node->left);
    const Node* right = without_brackets(node->as.value);
    if (left->type == NODE_LITERAL) {
        const Node* other = left;
        left              = right;
        right             = other;
    }
    if (left->type != NODE_VARIABLE || right->type != NODE_LITERAL || right->as.op != TokenNil) return NULL;
    const Variable* variable = find_variable(c, &left->as.name);
    return variable != NULL ? variable->tracked : NULL;
}

/*
 * Checks a condition like expression(), but tells what is known after each of its
 * results. Nothing of that counts yet when this returns.
 */
static Type* ways(Checker* c, const Node* node, const Want* want, Ways* result) {
    Flow* flow = &c->flow;
    Type* type = NULL;
    c->depth++;
    if (node->type == NODE_GROUPING) {
        type = ways(c, node->as.value, want, result);
    } else if (node->type == NODE_AND || node->type == NODE_OR) {
        type = finish(c, node, logical(c, node, result), want);
    } else if (node->type == NODE_UNARY && node->as.op != TokenMinus) {
        type = finish(c, node, not(c, node, result), want);
    } else {
        int start           = flow_mark(flow);
        type                = expression(c, node, want);
        int      mark       = flow_mark(flow);
        Tracked* checked    = checked_for_nil(c, node);
        if (checked != NULL && node->as.op == TokenNotEqual) flow_set(flow, checked, true);
        result->yes         = flow_since(flow, start);
        flow_undo(flow, mark);
        if (checked != NULL && node->as.op == TokenEqualEqual) flow_set(flow, checked, true);
        result->no          = flow_take(flow, start);
        result->yes.reached = result->no.reached = !is_kind(type, TYPE_NEVER);
    }
    c->depth--;
    return type;
}

/* 'and', 'or' and '!' where it doesn't matter what the result is. */
Type* either_way(Checker* c, const Node* node) {
    Ways    after;
    Type*   type = node->type == NODE_UNARY ? not(c, node, &after) : logical(c, node, &after);
    Outcome both = flow_join(&c->flow, &after.yes, &after.no);
    flow_apply(&c->flow, &both);
    return type;
}

/* ── if and match ── */

/* The place in the code of a side that decides its value: the last statement of a block, or its '}'. */
const Node* end_of_block(const Node* code) {
    return code->type == NODE_BLOCK && code->as.parts.last != NULL ? code->as.parts.last : code;
}

Sides new_sides(Checker* c, const Want* want) {
    Sides sides = {.next = *want, .type = simple_type(TYPE_NEVER), .start = flow_mark(&c->flow)};
    /* If one side is nil, the others may still settle it. finish_sides() goes on with this. */
    if (want->type != NULL && is_kind(want->type, TYPE_UNKNOWN)) sides.next = ANY_VALUE;
    return sides;
}

/* Combines the types of two sides whose value isn't used. If they differ, there is none. */
static Type* join_dropped(Type* joined, Type* side) {
    if (is_kind(joined, TYPE_NEVER)) return side;
    if (is_kind(side, TYPE_NEVER) || same_type(joined, side)) return joined;
    return simple_type(TYPE_NOTHING);
}

/* Adds what one side gives. */
static void join_side(Checker* c, Sides* sides, const Node* code, Type* type) {
    if (sides->next.use == DROPPED) {
        sides->type = join_dropped(sides->type, type);
        return;
    }
    if (type->kind == TYPE_NEVER) return;
    if (type->kind == TYPE_ERROR) sides->is_wrong = true;
    if (is_kind(sides->type, TYPE_NOTHING)) {
        if (!is_value_type(type)) return;
        report(c, end_of_block(code), sides->no_value, type);
        sides->type = simple_type(TYPE_ERROR);
        return;
    }
    if (can_be_nil(type)) sides->can_be_nil = true;
    if (type->kind == TYPE_NIL) {
        if (sides->next.type == NULL) sides->next = ANY_VALUE;
        return;
    }
    if (!is_lost(sides->type)) return;
    sides->type = without_nil(type); /* the first that tells something */
    if ((sides->next.type == NULL || sides->next.is_hint) && is_value_type(type))
        sides->next = (Want){.use = NEEDED, .type = sides->type, .or_nil = true, .what = sides->each, .like = ", like the first one"};
}

/* Checks the code of one side, starting with what is known now. Nothing that it changes counts for the others. */
void check_side(Checker* c, Sides* sides, const Node* code) {
    int     mark  = flow_mark(&c->flow);
    Type*   type  = settled(code->type == NODE_BLOCK ? block(c, code, &sides->next) : expression(c, code, &sides->next));
    Outcome after = flow_since(&c->flow, sides->start);
    after.reached = type->kind != TYPE_NEVER;
    flow_undo(&c->flow, mark);
    sides->after = flow_join(&c->flow, &sides->after, &after);
    join_side(c, sides, code, type);
}

/* Goes on after all sides. Returns the type of what they give. */
Type* finish_sides(Checker* c, const Node* node, Sides* sides, const Want* want) {
    flow_undo(&c->flow, sides->start);
    flow_apply(&c->flow, &sides->after);
    if (want->use == DROPPED) return sides->type;
    if (sides->is_wrong) quiet(sides->type);
    Type* type = or_nil(c, sides->type, sides->can_be_nil);
    return want->type != NULL && is_kind(want->type, TYPE_UNKNOWN) ? finish(c, node, type, want) : type;
}

Type* if_expression(Checker* c, const Node* node, const Want* want) {
    static const char NO_ELSE[] = "This if is used as a value, so it needs an else";
    bool  has_else = node->as.value != NULL;
    Want  needed   = *want;
    Token word     = {.start = node->start, .length = 2};
    if (!has_else && want->use == NEEDED) {
        report_token(c, &word, NO_ELSE);
        if (want->type != NULL) quiet(want->type);
        needed = DROP;
    }

    Sides sides    = new_sides(c, &needed);
    sides.each     = "Each side of an if";
    sides.no_value = "The first side of this if gives nothing back, but this one gives %T";
    for (const Node* branch = node->as.parts.first; branch != NULL; branch = branch->next) {
        Ways ways = condition(c, branch->as.arm.condition, "The condition of an if", "if ", " { }");
        int  mark = flow_mark(&c->flow);
        flow_apply(&c->flow, &ways.yes);
        check_side(c, &sides, branch->as.arm.value);
        flow_undo(&c->flow, mark);
        flow_apply(&c->flow, &ways.no);
    }
    if (has_else) {
        check_side(c, &sides, node->as.value);
        return finish_sides(c, node, &sides, &needed);
    }

    Outcome none = flow_since(&c->flow, sides.start); /* no condition was true */
    sides.after  = flow_join(&c->flow, &sides.after, &none);
    Type* type   = finish_sides(c, node, &sides, &needed);
    if (want->use == NEEDED) return simple_type(TYPE_ERROR);
    if (want->use == EITHER && is_value_type(type)) {
        report_token(c, &word, NO_ELSE);
        return simple_type(TYPE_ERROR);
    }
    return is_kind(type, TYPE_ERROR) ? type : simple_type(TYPE_NOTHING);
}
