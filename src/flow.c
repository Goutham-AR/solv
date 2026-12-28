#include "flow.h"
#include <stdlib.h>

/* ── Which variables get new values ── */

/* The state of the walk through the program. Names must mean the same as in codegen.c. */
typedef struct {
    Flow*       flow;
    Visible*    names; /* the innermost last */
    int         count;
    int         capacity;
    int         function; /* a number for each, 0 is the top level */
    int         function_count;
    const Node* statement; /* the top-level one, whose name is already defined */
} Walk;

static void define(Walk* w, const Token* name) {
    Flow* flow = w->flow;
    if (flow->variable_count == flow->variable_capacity) {
        int old                 = flow->variable_capacity;
        flow->variable_capacity = GROW_CAPACITY(old);
        flow->variables         = GROW_ARRAY(flow->heap, Tracked*, flow->variables, old, flow->variable_capacity);
    }
    if (w->count == w->capacity) {
        int old     = w->capacity;
        w->capacity = GROW_CAPACITY(old);
        w->names    = GROW_ARRAY(flow->heap, Visible, w->names, old, w->capacity);
    }
    Tracked* variable = POOL_NEW(flow->pool, Tracked);
    variable->name    = name->start;
    flow->variables[flow->variable_count++] = variable;
    w->names[w->count++] = (Visible){.name = *name, .variable = variable, .function = w->function};
}

static Visible* find_visible(Visible* names, int count, const Token* name) {
    for (int i = count - 1; i >= 0; i--) {
        if (identifiers_equal(&names[i].name, name)) return &names[i];
    }
    return NULL;
}

static void define_statement(Walk* w, const Node* node) {
    if (node != w->statement) define(w, &node->as.name);
}

static void add_new_value(Walk* w, const Token* name) {
    Flow*          flow  = w->flow;
    const Visible* found = find_visible(w->names, w->count, name);
    if (found == NULL) found = find_visible(flow->earlier, flow->earlier_count, name);
    if (found == NULL) return;

    Tracked* variable = found->variable;
    variable->new_values++;
    if (found->function != w->function) variable->changed_elsewhere = true;
    if (flow->new_value_count == flow->new_value_capacity) {
        int old                  = flow->new_value_capacity;
        flow->new_value_capacity = GROW_CAPACITY(old);
        flow->new_values         = GROW_ARRAY(flow->heap, NewValue, flow->new_values, old, flow->new_value_capacity);
    }
    flow->new_values[flow->new_value_count++] = (NewValue){.place = name->start, .variable = variable};
}

static void walk(Walk* w, const Node* node);

static void walk_all(Walk* w, const NodeList* list) {
    for (const Node* node = list->first; node != NULL; node = node->next) walk(w, node);
}

/* Code that runs at another time than the code around it. */
static int enter_function(Walk* w) {
    int outer   = w->function;
    w->function = ++w->function_count;
    return outer;
}

static void define_pattern(Walk* w, const Node* node) {
    if (node->type == NODE_NAME_PATTERN || node->type == NODE_TYPE_PATTERN) define(w, &node->as.pattern.name);
    if (node->type != NODE_VARIANT_PATTERN) return; /* there are no names between '|' */
    for (const Node* part = node->as.pattern.parts.first; part != NULL; part = part->next) define_pattern(w, part);
}

/* Goes through a node, but not through what is on its left. */
static void walk_node(Walk* w, const Node* node) {
    int names = w->count;
    switch (node->type) {
    case NODE_ASSIGN:
        add_new_value(w, &node->as.name);
        walk(w, node->as.value);
        return;
    case NODE_GROUPING: case NODE_UNARY: case NODE_BINARY: case NODE_SET_FIELD: case NODE_FIELD_VALUE:
    case NODE_EXPRESSION_STATEMENT: case NODE_RETURN:
        walk(w, node->as.value);
        return;
    case NODE_GET_INDEX: case NODE_SET_INDEX: case NODE_MAP_ENTRY:
        walk(w, node->as.key);
        walk(w, node->as.value);
        return;
    case NODE_AND: case NODE_OR: case NODE_CALL: case NODE_INVOKE: case NODE_LIST: case NODE_MAP:
    case NODE_STRUCT_VALUE:
        walk_all(w, &node->as.parts);
        return;
    case NODE_IF:
        walk_all(w, &node->as.parts);
        walk(w, node->as.value);
        return;
    case NODE_MATCH:
        walk(w, node->as.value);
        walk_all(w, &node->as.parts);
        return;
    case NODE_BRANCH: case NODE_ARM:
        if (node->type == NODE_ARM) define_pattern(w, node->as.arm.pattern);
        walk(w, node->as.arm.condition);
        walk(w, node->as.arm.value);
        break;
    case NODE_BLOCK:
        walk_all(w, &node->as.parts);
        break;
    case NODE_FUNCTION: {
        int outer = enter_function(w);
        for (const Node* part = node->as.function.parameters.first; part != NULL; part = part->next)
            define(w, &part->as.name);
        walk(w, node->as.function.needs);
        walk(w, node->as.function.body);
        w->function = outer;
        break;
    }
    case NODE_WHILE: case NODE_FOR: case NODE_FOR_IN:
        walk(w, node->as.loop.list);
        if (node->type == NODE_FOR_IN) define(w, &node->as.loop.name);
        walk(w, node->as.loop.start);
        walk(w, node->as.loop.condition);
        walk(w, node->as.loop.step);
        walk(w, node->as.loop.body);
        break;
    case NODE_DEF_VARIABLE:
        walk(w, node->as.value);
        define_statement(w, node);
        return;
    case NODE_DEF_FUNCTION:
        define_statement(w, node);
        walk(w, node->as.value);
        return;
    case NODE_DEF_METHOD:
        walk(w, node->as.method.function);
        return;
    case NODE_ENUM:
        define_statement(w, node);
        return;
    case NODE_STRUCT:
        define_statement(w, node);
        for (const Node* field = node->as.parts.first; field != NULL; field = field->next) {
            int outer = enter_function(w);
            walk(w, field->as.value);
            w->function = outer;
        }
        return;
    default:
        return;
    }
    w->count = names; /* the end of a scope */
}

static void walk(Walk* w, const Node* node) {
    if (node == NULL) return;
    const Node* part = node;
    while (part->left != NULL) part = part->left;
    for (; part != node; part = part->outer) walk_node(w, part);
    walk_node(w, node);
}

static int compare_places(const char* a, const char* b) { return a < b ? -1 : a > b; }

static int compare_variables(const void* a, const void* b) {
    return compare_places((*(Tracked* const*)a)->name, (*(Tracked* const*)b)->name);
}

void flow_init(Flow* flow, Heap* heap, Pool* pool) {
    *flow      = (Flow){.heap = heap, .pool = pool, .top_level.is_top_level = true};
    flow->here = &flow->top_level;
}

/* Keeps a name of the top level for later lines, which find the last one if there are more. */
static void keep_name(Flow* flow, Visible name) {
    if (flow->earlier_count == flow->earlier_capacity) {
        int old                = flow->earlier_capacity;
        flow->earlier_capacity = GROW_CAPACITY(old);
        flow->earlier          = GROW_ARRAY(flow->heap, Visible, flow->earlier, old, flow->earlier_capacity);
    }
    flow->earlier[flow->earlier_count++] = name;
}

void flow_start(Flow* flow, const Node* program, bool is_line) {
    flow_undo(flow, 0);
    flow->is_line         = is_line;
    flow->new_value_count = 0;
    flow->variable_count  = 0;

    Walk w = {.flow = flow};
    /* The names of the top level can be used everywhere. */
    for (const Node* node = program->as.parts.first; node != NULL; node = node->next) {
        if (!defines_name(node)) continue;
        define(&w, &node->as.name);
        w.names[w.count - 1].variable->is_open = flow->is_line;
    }
    for (const Node* node = program->as.parts.first; node != NULL; node = node->next) {
        w.statement = node;
        walk(&w, node);
    }
    for (int i = 0; flow->is_line && i < w.count; i++) keep_name(flow, w.names[i]);
    FREE_ARRAY(flow->heap, Visible, w.names, w.capacity);
    if (flow->variable_count > 0)
        qsort(flow->variables, (size_t)flow->variable_count, sizeof(Tracked*), compare_variables);
}

void flow_free(Flow* flow) {
    FREE_ARRAY(flow->heap, Tracked*, flow->variables, flow->variable_capacity);
    FREE_ARRAY(flow->heap, NewValue, flow->new_values, flow->new_value_capacity);
    FREE_ARRAY(flow->heap, Change, flow->changes, flow->change_capacity);
    FREE_ARRAY(flow->heap, Visible, flow->earlier, flow->earlier_capacity);
}

Tracked* flow_find(const Flow* flow, const Token* name) {
    int low = 0, high = flow->variable_count - 1;
    while (low <= high) {
        int middle = low + (high - low) / 2;
        int order  = compare_places(name->start, flow->variables[middle]->name);
        if (order == 0) return flow->variables[middle];
        if (order < 0) high = middle - 1;
        else           low  = middle + 1;
    }
    return NULL;
}

/* The position of the first new value at `place` or after it. */
static int first_new_value(const Flow* flow, const char* place) {
    int low = 0, high = flow->new_value_count;
    while (low < high) {
        int middle = low + (high - low) / 2;
        if (flow->new_values[middle].place < place) low  = middle + 1;
        else                                        high = middle;
    }
    return low;
}

/* ── What is known now ── */

void flow_enter(Flow* flow, Body* body, bool is_inside) {
    *body      = (Body){.around = is_inside ? flow->here : NULL, .outer = flow->here, .mark = flow->change_count};
    flow->here = body;
}

void flow_leave(Flow* flow) {
    flow_undo(flow, flow->here->mark);
    flow->here = flow->here->outer;
}

/* Whether what the code `in` knows about the variable, or NULL, counts here. */
static bool counts_here(const Flow* flow, const Tracked* variable, const Body* in) {
    if (in == NULL || in == flow->here) return in != NULL;
    if (variable->new_values > 0 || variable->is_open) return false;
    const Body* body = flow->here->around;
    while (body != NULL && body != in) body = body->around;
    return body != NULL;
}

bool flow_not_nil(const Flow* flow, const Tracked* variable, const char* place) {
    return counts_here(flow, variable, variable->not_nil_in) ||
           (variable->starts_not_nil && variable->new_values == 0 && !variable->is_open && variable->name < place);
}

static void change(Flow* flow, Tracked* variable, const Body* not_nil_in) {
    if (variable->not_nil_in == not_nil_in) return;
    if (flow->change_count == flow->change_capacity) {
        int old               = flow->change_capacity;
        flow->change_capacity = GROW_CAPACITY(old);
        flow->changes         = GROW_ARRAY(flow->heap, Change, flow->changes, old, flow->change_capacity);
    }
    flow->changes[flow->change_count++] = (Change){.variable = variable, .before = variable->not_nil_in};
    variable->not_nil_in                = not_nil_in;
}

void flow_set(Flow* flow, Tracked* variable, bool not_nil) {
    if (!not_nil) variable->loop = NULL;
    if (variable->changed_elsewhere || (variable->is_open && !flow->here->is_top_level)) not_nil = false;
    change(flow, variable, not_nil ? flow->here : NULL);
}

void flow_forget(Flow* flow, const char* start, const char* end, const Node* loop) {
    for (int i = first_new_value(flow, start); i < flow->new_value_count && flow->new_values[i].place < end; i++) {
        Tracked* variable = flow->new_values[i].variable;
        if (variable->not_nil_in != NULL) variable->loop = loop;
        change(flow, variable, NULL);
    }
}

bool flow_changes(const Flow* flow, const Tracked* variable, const char* start, const char* end) {
    for (int i = first_new_value(flow, start); i < flow->new_value_count && flow->new_values[i].place < end; i++) {
        if (flow->new_values[i].variable == variable) return true;
    }
    return false;
}

/* ── Outcomes ── */

int flow_mark(const Flow* flow) { return flow->change_count; }

void flow_undo(Flow* flow, int mark) {
    while (flow->change_count > mark) {
        const Change* last         = &flow->changes[--flow->change_count];
        last->variable->not_nil_in = last->before;
    }
}

Outcome flow_since(Flow* flow, int mark) {
    Outcome outcome = {.reached = true};
    int     stamp   = ++flow->stamp;
    if (flow->change_count == mark) return outcome;
    outcome.count   = flow->change_count - mark;
    outcome.changes = ALLOCATE(flow->heap, Change, outcome.count);
    int count       = 0;
    for (int i = mark; i < flow->change_count; i++) {
        Tracked* variable = flow->changes[i].variable;
        if (variable->stamp == stamp) continue;
        variable->stamp = stamp;
        if (variable->not_nil_in == flow->changes[i].before) continue;
        outcome.changes[count++] = (Change){variable, flow->changes[i].before, variable->not_nil_in};
    }
    outcome.changes = GROW_ARRAY(flow->heap, Change, outcome.changes, outcome.count, count);
    outcome.count   = count;
    return outcome;
}

Outcome flow_take(Flow* flow, int mark) {
    Outcome outcome = flow_since(flow, mark);
    flow_undo(flow, mark);
    return outcome;
}

void flow_drop(Flow* flow, Outcome* outcome) {
    FREE_ARRAY(flow->heap, Change, outcome->changes, outcome->count);
    *outcome = (Outcome){0};
}

void flow_apply(Flow* flow, Outcome* outcome) {
    for (int i = 0; i < outcome->count; i++) change(flow, outcome->changes[i].variable, outcome->changes[i].after);
    flow_drop(flow, outcome);
}

/* Adds what both outcomes know about the variables in `from`, unless they were already added. */
static void add_common(const Flow* flow, Outcome* joined, const Outcome* from, int stamp) {
    for (int i = 0; i < from->count; i++) {
        Tracked* variable = from->changes[i].variable;
        if (variable->stamp != stamp) continue;
        variable->stamp   = 0;
        const Body* after = variable->first;
        if (variable->first != variable->second)
            after = counts_here(flow, variable, variable->first) && counts_here(flow, variable, variable->second)
                ? flow->here : NULL;
        if (after == from->changes[i].before) continue;
        joined->changes[joined->count++] = (Change){variable, from->changes[i].before, after};
    }
}

Outcome flow_join(Flow* flow, Outcome* a, Outcome* b) {
    Outcome joined = !b->reached ? *a : *b;
    if (!a->reached || !b->reached) {
        flow_drop(flow, b->reached ? a : b);
        return joined;
    }
    int stamp = ++flow->stamp;
    for (int i = 0; i < a->count; i++) {
        Change* change            = &a->changes[i];
        change->variable->stamp   = stamp;
        change->variable->first   = change->after;
        change->variable->second  = change->before;
    }
    for (int i = 0; i < b->count; i++) {
        Change* change = &b->changes[i];
        if (change->variable->stamp != stamp) change->variable->first = change->before;
        change->variable->stamp  = stamp;
        change->variable->second = change->after;
    }
    int count = a->count + b->count;
    joined    = (Outcome){.reached = true};
    if (count > 0) joined.changes = ALLOCATE(flow->heap, Change, count);
    add_common(flow, &joined, a, stamp);
    add_common(flow, &joined, b, stamp);
    joined.changes = GROW_ARRAY(flow->heap, Change, joined.changes, count, joined.count);
    flow_drop(flow, a);
    flow_drop(flow, b);
    return joined;
}
