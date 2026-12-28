#include "cases.h"
#include "escapes.h"
#include "scanner.h"
#include <math.h>
#include <string.h>

/*
 * The question is always the same: is there a value that a new pattern fits, but none
 * of the patterns above it? All of them become rows of a table, at first with one
 * column. Then this goes through what the value in the first column can be. For each
 * case, such as a variant, only the rows that fit it are left, and what the variant
 * holds takes the place of the column. In the end, there are no columns left. If there
 * are also no rows left, the cases on the way there describe such a value.
 *
 * A pattern with a type, and all patterns for an any, first split a column by the types
 * in it. After that, the column has a value of only one type, for which the pattern
 * with that type fits everything.
 *
 * See "Warnings for pattern matching" by Luc Maranget (2007).
 */

/* With certain patterns, the number of steps doubles with each new one. */
#define WORK_MAX  20000000
#define DEPTH_MAX 2000

/* A pattern in the table is NULL if it fits everything. */
typedef const Node* Pattern;

typedef struct {
    Pattern* cells; /* row by row */
    int      rows;
    int      columns;
} Table;

typedef enum { CASE_NIL, CASE_TRUE, CASE_FALSE, CASE_VARIANT, CASE_STRING, CASE_NUMBERS } CaseKind;

/* What a value can be. */
typedef struct {
    CaseKind       kind;
    const Variant* variant;
    const Node*    string;
    double         low; /* NUMBERS: that number, or if `high` is another, all between them */
    double         high;
} Case;

/* A decision on the way to a value. Those for what a variant holds come right after it. */
typedef enum { STEP_ANY, STEP_CASE, STEP_WHOLE_VARIANT /* whatever it holds */ } StepKind;

typedef struct Step {
    StepKind kind;
    Case     fits;
} Step;

static const Node NIL_VALUE   = {.type = NODE_LITERAL, .as.op = TokenNil};
static const Node NIL_PATTERN = {.type = NODE_VALUE_PATTERN, .as.pattern.low = (Node*)&NIL_VALUE};

void cases_init(Cases* cases, Heap* heap, TypeMaker* types, Type* type) {
    *cases = (Cases){.heap = heap, .types = types, .type = settled(type)};
}

void cases_free(Cases* cases) {
    FREE_ARRAY(cases->heap, Pattern, cases->rows, cases->capacity);
    FREE_ARRAY(cases->heap, Step, cases->steps, cases->step_capacity);
}

void cases_add(Cases* cases, const Node* pattern) {
    if (cases->count == cases->capacity) {
        int old         = cases->capacity;
        cases->capacity = GROW_CAPACITY(old);
        cases->rows     = GROW_ARRAY(cases->heap, Pattern, cases->rows, old, cases->capacity);
    }
    cases->rows[cases->count++] = pattern;
}

void cases_add_nil(Cases* cases) { cases_add(cases, &NIL_PATTERN); }

const Variant* find_variant(Type* type, const Token* name) {
    for (int i = 0; i < type->as.declared.variant_count; i++) {
        const Variant* variant = &type->as.declared.variants[i];
        if (identifiers_equal(&variant->name, name)) return variant;
    }
    return NULL;
}

/* ── Single patterns ── */

static double low_end(const Node* range) {
    return range->as.pattern.low != NULL ? range->as.pattern.low->as.number : -INFINITY;
}

static double high_end(const Node* range) {
    return range->as.pattern.high != NULL ? range->as.pattern.high->as.number : INFINITY;
}

static bool range_has(const Node* range, double number) {
    if (range->as.pattern.low != NULL && number < range->as.pattern.low->as.number) return false;
    if (range->as.pattern.high == NULL) return true;
    double high = range->as.pattern.high->as.number;
    return range->as.pattern.inclusive ? number <= high : number < high;
}

bool is_empty_range(const Node* pattern) {
    double low = low_end(pattern), high = high_end(pattern);
    return low > high || (low == high && !pattern->as.pattern.inclusive);
}

static bool same_text(const Node* a, const Node* b) {
    StringReader left  = read_string(a->start + 1, a->length - 2);
    StringReader right = read_string(b->start + 1, b->length - 2);
    while (true) {
        char one = 0, other = 0;
        bool goes_on = next_byte(&left, &one);
        if (goes_on != next_byte(&right, &other) || one != other) return false;
        if (!goes_on) return true;
    }
}

/* Whether a pattern without '|' fits a case. The numbers in one case either all fit or none does. */
static bool fits_case(Pattern pattern, const Case* wanted) {
    if (pattern == NULL) return true;
    if (pattern->type == NODE_TYPE_PATTERN) return false; /* only nil is compared with it, see search_type() */
    if (pattern->type == NODE_VARIANT_PATTERN)
        return wanted->kind == CASE_VARIANT && identifiers_equal(&pattern->as.pattern.name, &wanted->variant->name);
    if (pattern->type == NODE_RANGE_PATTERN) {
        if (wanted->kind != CASE_NUMBERS) return false;
        if (wanted->low == wanted->high) return range_has(pattern, wanted->low);
        return low_end(pattern) <= wanted->low && wanted->high <= high_end(pattern);
    }
    const Node* value = pattern->as.pattern.low;
    switch (value->type) {
    case NODE_NUMBER:
        return wanted->kind == CASE_NUMBERS && wanted->low == wanted->high && value->as.number == wanted->low;
    case NODE_STRING:
        return wanted->kind == CASE_STRING && same_text(value, wanted->string);
    default:
        return wanted->kind == (value->as.op == TokenNil ? CASE_NIL : value->as.op == TokenTrue ? CASE_TRUE : CASE_FALSE);
    }
}

/* The case that a pattern stands for, unless it is a range or fits everything. */
static Case case_of(Type* type, Pattern pattern) {
    if (pattern->type == NODE_VARIANT_PATTERN)
        return (Case){.kind = CASE_VARIANT, .variant = find_variant(without_nil(type), &pattern->as.pattern.name)};
    const Node* value = pattern->as.pattern.low;
    if (value->type == NODE_NUMBER) return (Case){.kind = CASE_NUMBERS, .low = value->as.number, .high = value->as.number};
    if (value->type == NODE_STRING) return (Case){.kind = CASE_STRING, .string = value};
    return (Case){.kind = value->as.op == TokenNil ? CASE_NIL : value->as.op == TokenTrue ? CASE_TRUE : CASE_FALSE};
}

/* The type of the values that a pattern can fit, or NULL if it fits everything. */
static Type* type_of_pattern(Pattern pattern) {
    if (pattern == NULL) return NULL;
    if (pattern->type == NODE_VARIANT_PATTERN || pattern->type == NODE_TYPE_PATTERN) return pattern->as.pattern.fits;
    if (pattern->type == NODE_RANGE_PATTERN) return simple_type(TYPE_NUMBER);
    const Node* value = pattern->as.pattern.low;
    if (value->type == NODE_NUMBER) return simple_type(TYPE_NUMBER);
    if (value->type == NODE_STRING) return simple_type(TYPE_STRING);
    return simple_type(value->as.op == TokenNil ? TYPE_NIL : TYPE_BOOL);
}

/* The pattern as it stands in the table. */
static Pattern cell(const Node* node, const Node* nil) {
    if (node == nil) return &NIL_PATTERN;
    return node->type == NODE_ANY_PATTERN || node->type == NODE_NAME_PATTERN ? NULL : node;
}

/* The patterns between the '|' of a cell, one after the other. Starts with `last` NULL. */
static bool next_part(Pattern pattern, Pattern* last) {
    bool either = pattern != NULL && pattern->type == NODE_EITHER_PATTERN;
    if (!either) return false;
    *last = *last == NULL ? pattern->as.pattern.parts.first : (*last)->next;
    return *last != NULL;
}

/* ── The table ── */

/* The state of one search. */
typedef struct {
    Cases*      cases;
    const Node* nil; /* the part of the new pattern that is replaced by nil, or NULL */
    int         depth;
} Search;

static bool give_up(Search* s, long work) {
    s->cases->work = work > WORK_MAX - s->cases->work ? WORK_MAX : s->cases->work + (int)work;
    if (s->cases->work >= WORK_MAX || s->depth > DEPTH_MAX) s->cases->gave_up = true;
    return s->cases->gave_up;
}

static void add_step(Cases* cases, StepKind kind, const Case* fits) {
    if (cases->step_count == cases->step_capacity) {
        int old              = cases->step_capacity;
        cases->step_capacity = GROW_CAPACITY(old);
        cases->steps         = GROW_ARRAY(cases->heap, Step, cases->steps, old, cases->step_capacity);
    }
    cases->steps[cases->step_count++] = (Step){.kind = kind, .fits = fits != NULL ? *fits : (Case){0}};
}

/* Writes a row in which `first`, with what it holds, takes the place of the first cell of `row`. */
static void write_row(Pattern* to, Pattern first, const Pattern* row, int columns, int holds, const Node* nil) {
    const Node* part = first != NULL && first->type == NODE_VARIANT_PATTERN ? first->as.pattern.parts.first : NULL;
    for (int i = 0; i < holds; i++) {
        to[i] = part != NULL ? cell(part, nil) : NULL;
        if (part != NULL) part = part->next;
    }
    for (int i = 1; i < columns; i++) to[holds + i - 1] = row[i];
}

/* The rows that fit a case of the first column, which what the case holds then replaces. */
static Table rows_for(Search* s, const Table* table, const Case* wanted) {
    int   holds  = wanted->kind == CASE_VARIANT ? wanted->variant->count : 0;
    Table result = {.columns = table->columns - 1 + holds};
    for (int pass = 0; pass < 2; pass++) { /* the first one only counts them */
        if (pass == 1) {
            if (result.rows == 0 || result.columns == 0) return result;
            result.cells = ALLOCATE(s->cases->heap, Pattern, (long)result.rows * result.columns);
            result.rows  = 0;
        }
        for (int i = 0; i < table->rows; i++) {
            const Pattern* row  = &table->cells[(long)i * table->columns];
            Pattern        part = NULL;
            bool           either = next_part(row[0], &part);
            if (!either) part = row[0];
            do {
                if (!fits_case(part, wanted)) continue;
                if (pass == 1)
                    write_row(&result.cells[(long)result.rows * result.columns], part, row, table->columns, holds, NULL);
                result.rows++;
            } while (either && next_part(row[0], &part));
        }
    }
    return result;
}

/* The rows that fit everything in the first column, without that. */
static Table rows_for_rest(Search* s, const Table* table) {
    Table result = {.columns = table->columns - 1};
    for (int i = 0; i < table->rows; i++) result.rows += table->cells[(long)i * table->columns] == NULL;
    if (result.rows == 0 || result.columns == 0) return result;
    result.cells = ALLOCATE(s->cases->heap, Pattern, (long)result.rows * result.columns);
    Pattern* to  = result.cells;
    for (int i = 0; i < table->rows; i++) {
        const Pattern* row = &table->cells[(long)i * table->columns];
        if (row[0] != NULL) continue;
        memcpy(to, row + 1, sizeof(Pattern) * (size_t)result.columns);
        to += result.columns;
    }
    return result;
}

static void free_table(Search* s, Table* table) {
    if (table->cells != NULL) FREE_ARRAY(s->cases->heap, Pattern, table->cells, (long)table->rows * table->columns);
    table->cells = NULL;
}

static bool search(Search* s, const Table* table, const Pattern* row, Type** types);

/* Goes on with a case in the first column. `first` is the pattern there. */
static bool search_case(Search* s, const Table* table, const Pattern* row, Pattern first, Type** types,
                        const Case* wanted) {
    Heap*    heap    = s->cases->heap;
    int      holds   = wanted->kind == CASE_VARIANT ? wanted->variant->count : 0;
    int      columns = table->columns - 1 + holds;
    int      steps   = s->cases->step_count;
    if (give_up(s, (long)(table->rows + 1) * (table->columns + 1))) return false;
    /* What the variant holds gets new types then, and those need memory. */
    if (holds > 0 && wanted->variant->type->as.declared.argument_count > 0 && give_up(s, 100L * holds)) return false;

    Table    rest       = rows_for(s, table, wanted);
    Pattern* rest_row   = ALLOCATE(heap, Pattern, columns + 1);
    Type**   rest_types = ALLOCATE(heap, Type*, columns + 1);
    write_row(rest_row, first, row, table->columns, holds, s->nil);
    for (int i = 0; i < holds; i++) rest_types[i] = settled(value_of_variant(s->cases->types, types[0], wanted->variant, i));
    for (int i = 1; i < table->columns; i++) rest_types[holds + i - 1] = types[i];

    add_step(s->cases, STEP_CASE, wanted);
    s->depth++;
    bool found = search(s, &rest, rest_row, rest_types);
    s->depth--;
    if (!found) s->cases->step_count = steps;

    free_table(s, &rest);
    FREE_ARRAY(heap, Pattern, rest_row, columns + 1);
    FREE_ARRAY(heap, Type*, rest_types, columns + 1);
    return found;
}

/* Goes on without the first column, whose value is something that only rows that fit everything there cover. */
static bool search_rest(Search* s, const Table* table, const Pattern* row, Type** types, StepKind kind,
                        const Case* example) {
    int steps = s->cases->step_count;
    if (give_up(s, (long)(table->rows + 1) * (table->columns + 1))) return false;
    Table rest = rows_for_rest(s, table);
    add_step(s->cases, kind, example);
    s->depth++;
    bool found = search(s, &rest, row + 1, types + 1);
    s->depth--;
    if (!found) s->cases->step_count = steps;
    free_table(s, &rest);
    return found;
}

/* Case number `i` of a type, starting with those of the T in a 'T?'. Returns false after the last one. */
static bool get_case(Type* type, int i, Case* result) {
    Type* inner = without_nil(type);
    if (inner->kind == TYPE_BOOL && i < 2) {
        *result = (Case){.kind = i == 0 ? CASE_TRUE : CASE_FALSE};
        return true;
    }
    if (inner->kind == TYPE_ENUM && i < inner->as.declared.variant_count) {
        *result = (Case){.kind = CASE_VARIANT, .variant = &inner->as.declared.variants[i]};
        return true;
    }
    int  before  = inner->kind == TYPE_BOOL ? 2 : inner->kind == TYPE_ENUM ? inner->as.declared.variant_count : 0;
    bool has_nil = type->kind == TYPE_OPTIONAL || type->kind == TYPE_NIL;
    *result      = (Case){.kind = CASE_NIL};
    return has_nil && i == before;
}

/* Whether the cases of a type are all that there are. If not, only '_' or a name covers the rest. */
static bool has_all_cases(Type* type) {
    TypeKind kind = without_nil(type)->kind;
    return kind == TYPE_BOOL || kind == TYPE_ENUM || kind == TYPE_NIL;
}

/* Whether a pattern in the first column is only there for this case. */
static bool is_used(const Table* table, const Case* wanted) {
    for (int i = 0; i < table->rows; i++) {
        Pattern first = table->cells[(long)i * table->columns];
        Pattern part  = NULL;
        if (first == NULL) continue;
        if (!next_part(first, &part)) {
            if (fits_case(first, wanted)) return true;
            continue;
        }
        do {
            if (fits_case(part, wanted)) return true;
        } while (next_part(first, &part));
    }
    return false;
}

/* The new pattern fits everything in the first column. */
static bool search_any(Search* s, const Table* table, const Pattern* row, Type** types) {
    Case wanted;
    bool any = false;
    for (int i = 0; i < table->rows && !any; i++) any = table->cells[(long)i * table->columns] != NULL;
    if (!any && table->rows > 0) return search_rest(s, table, row, types, STEP_ANY, NULL);

    for (int i = 0; get_case(types[0], i, &wanted); i++) {
        if (give_up(s, table->rows)) return false;
        if (is_used(table, &wanted)) continue;
        StepKind kind = wanted.kind == CASE_VARIANT ? STEP_WHOLE_VARIANT : STEP_CASE;
        return search_rest(s, table, row, types, kind, &wanted);
    }
    /* A number can also be the result of 0 / 0, which no range has in it. */
    if (!has_all_cases(types[0])) return search_rest(s, table, row, types, STEP_ANY, NULL);

    for (int i = 0; get_case(types[0], i, &wanted); i++) {
        if (search_case(s, table, row, NULL, types, &wanted)) return true;
    }
    return false;
}

static int compare_numbers(const void* a, const void* b) {
    double x = *(const double*)a, y = *(const double*)b;
    return x < y ? -1 : x > y;
}

/* The new pattern has a range in the first column. The ends of all ranges there split it into cases. */
static bool search_range(Search* s, const Table* table, const Pattern* row, Pattern range, Type** types) {
    int parts = 1;
    for (int i = 0; i < table->rows; i++) {
        Pattern first = table->cells[(long)i * table->columns];
        parts += first != NULL && first->type == NODE_EITHER_PATTERN ? first->as.pattern.parts.count : 1;
    }
    if (give_up(s, (long)parts)) return false;
    double* ends  = ALLOCATE(s->cases->heap, double, 2 * (long)parts);
    int     count = 0;
    ends[count++] = low_end(range);
    ends[count++] = high_end(range);
    for (int i = 0; i < table->rows; i++) {
        Pattern first = table->cells[(long)i * table->columns];
        Pattern part  = NULL;
        bool    either = next_part(first, &part);
        if (!either) part = first;
        do {
            if (part == NULL) continue;
            bool is_range = part->type == NODE_RANGE_PATTERN;
            if (!is_range && (part->type != NODE_VALUE_PATTERN || part->as.pattern.low->type != NODE_NUMBER)) continue;
            double low = is_range ? low_end(part) : part->as.pattern.low->as.number;
            double high = is_range ? high_end(part) : low;
            if (low > ends[0] && low < ends[1])   ends[count++] = low;
            if (high > ends[0] && high < ends[1]) ends[count++] = high;
        } while (either && next_part(first, &part));
    }
    qsort(ends, (size_t)count, sizeof(double), compare_numbers);

    bool found = false;
    for (int i = 0; i < count && !found; i++) {
        if (i > 0 && ends[i] == ends[i - 1]) continue;
        Case number = {.kind = CASE_NUMBERS, .low = ends[i], .high = ends[i]};
        if (range_has(range, ends[i])) found = search_case(s, table, row, NULL, types, &number);
        int next = i + 1;
        while (next < count && ends[next] == ends[i]) next++;
        if (next == count || found) continue;
        Case between = {.kind = CASE_NUMBERS, .low = ends[i], .high = ends[next]};
        found        = search_case(s, table, row, NULL, types, &between);
    }
    FREE_ARRAY(s->cases->heap, double, ends, 2 * (long)parts);
    return found;
}

/* The rows whose first pattern can fit a value of a type. One with only that type fits all of them. */
static Table rows_for_type(Search* s, const Table* table, Type* type) {
    Table result = {.columns = table->columns};
    for (int pass = 0; pass < 2; pass++) { /* the first one only counts them */
        if (pass == 1) {
            if (result.rows == 0) return result;
            result.cells = ALLOCATE(s->cases->heap, Pattern, (long)result.rows * result.columns);
            result.rows  = 0;
        }
        for (int i = 0; i < table->rows; i++) {
            const Pattern* row    = &table->cells[(long)i * table->columns];
            Pattern        part   = NULL;
            bool           either = next_part(row[0], &part);
            if (!either) part = row[0];
            do {
                Type* its_type = type_of_pattern(part);
                if (its_type != NULL && !same_type(its_type, type)) continue;
                if (pass == 1) {
                    Pattern* to = &result.cells[(long)result.rows * result.columns];
                    memcpy(to, row, sizeof(Pattern) * (size_t)result.columns);
                    to[0] = part != NULL && part->type == NODE_TYPE_PATTERN ? NULL : part;
                }
                result.rows++;
            } while (either && next_part(row[0], &part));
        }
    }
    return result;
}

/* Goes on with only the values of one type in the first column. `first` is the pattern there. */
static bool search_type(Search* s, const Table* table, const Pattern* row, Pattern first, Type** types, Type* type) {
    Heap* heap = s->cases->heap;
    if (give_up(s, (long)(table->rows + 1) * (table->columns + 1))) return false;
    Table    rest       = rows_for_type(s, table, type);
    Pattern* rest_row   = ALLOCATE(heap, Pattern, table->columns);
    Type**   rest_types = ALLOCATE(heap, Type*, table->columns);
    memcpy(rest_row, row, sizeof(Pattern) * (size_t)table->columns);
    memcpy(rest_types, types, sizeof(Type*) * (size_t)table->columns);
    rest_row[0]   = first != NULL && first->type == NODE_TYPE_PATTERN ? NULL : first;
    rest_types[0] = settled(type);
    s->depth++;
    bool found = search(s, &rest, rest_row, rest_types);
    s->depth--;
    free_table(s, &rest);
    FREE_ARRAY(heap, Pattern, rest_row, table->columns);
    FREE_ARRAY(heap, Type*, rest_types, table->columns);
    return found;
}

/* Whether a pattern in the first column has a type. */
static bool has_type_pattern(const Table* table, Pattern first) {
    for (int i = -1; i < table->rows; i++) {
        Pattern cell = i < 0 ? first : table->cells[(long)i * table->columns];
        Pattern part = NULL;
        bool either  = next_part(cell, &part);
        if (!either) part = cell;
        do {
            if (part != NULL && part->type == NODE_TYPE_PATTERN) return true;
        } while (either && next_part(cell, &part));
    }
    return false;
}

/* Whether there are values, one for each column, that the new row fits, but none in the table. */
static bool search(Search* s, const Table* table, const Pattern* row, Type** types) {
    if (table->columns == 0) return table->rows == 0;
    if (table->rows == 0 && s->cases->step_count > 0) return true; /* nothing more is needed to be such a value */
    Pattern first  = row[0];
    bool    is_any = types[0]->kind == TYPE_ANY;
    bool    splits = is_any || has_type_pattern(table, first);
    if (first == NULL && splits && !is_any) {
        const Case nil = {.kind = CASE_NIL};
        if (types[0]->kind == TYPE_OPTIONAL && search_case(s, table, row, NULL, types, &nil)) return true;
        return search_type(s, table, row, NULL, types, without_nil(types[0]));
    }
    /*
     * An any can always be of a type that is in none of the patterns. If they cover
     * that, they cover everything.
     */
    if (first == NULL) return search_any(s, table, row, types);

    Pattern part   = NULL;
    bool    either = next_part(first, &part);
    if (!either) part = first;
    do {
        bool found = false;
        if (splits && !is_kind(type_of_pattern(part), TYPE_NIL)) {
            found = search_type(s, table, row, part, types, type_of_pattern(part));
        } else if (part->type == NODE_RANGE_PATTERN) {
            found = search_range(s, table, row, part, types);
        } else {
            Case wanted = case_of(types[0], part);
            found       = search_case(s, table, row, part, types, &wanted);
        }
        if (found) return true;
    } while (either && next_part(first, &part));
    return false;
}

static bool search_all(Cases* cases, Pattern pattern, const Node* nil) {
    Search s     = {.cases = cases, .nil = nil};
    Table  table = {.rows = cases->count, .columns = 1};
    if (cases->count > 0) table.cells = ALLOCATE(cases->heap, Pattern, cases->count);
    for (int i = 0; i < cases->count; i++) table.cells[i] = cell(cases->rows[i], NULL);
    cases->step_count = 0;
    bool found        = search(&s, &table, &pattern, &cases->type);
    free_table(&s, &table);
    return found;
}

bool cases_reach(Cases* cases, const Node* pattern, const Node* nil) {
    return search_all(cases, cell(pattern, nil), nil) || cases->gave_up;
}

/* ── Examples ── */

/* Writes the step at `*position` with all that belong to it, and moves on to the next. */
static void write_step(const Cases* cases, Text* text, int* position) {
    const Step*    step    = *position < cases->step_count ? &cases->steps[*position] : NULL;
    const Variant* variant = step != NULL ? step->fits.variant : NULL;
    (*position)++;
    if (step == NULL || step->kind == STEP_ANY) {
        text_add_string(text, "_");
    } else if (variant != NULL) {
        write_declared_name(text, variant->type);
        text_add_string(text, ".");
        text_add(text, variant->name.start, variant->name.length);
        for (int i = 0; i < variant->count; i++) {
            text_add_string(text, i == 0 ? "(" : ", ");
            if (step->kind == STEP_CASE) write_step(cases, text, position);
            else                         text_add_string(text, "_");
        }
        if (variant->count > 0) text_add_string(text, ")");
    } else {
        text_add_string(text, step->fits.kind == CASE_NIL ? "nil" : step->fits.kind == CASE_TRUE ? "true" : "false");
    }
}

bool cases_missing(Cases* cases, Text* example) {
    if (!search_all(cases, NULL, NULL)) return cases->gave_up;
    int position = 0;
    if (example != NULL) write_step(cases, example, &position);
    return true;
}
