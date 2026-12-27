#include "equal.h"
#include "object.h"

typedef struct {
    const Obj* a;
    const Obj* b;
} Pair;

/*
 * The pairs of lists, maps, structs and enums that have to be equal, each only once.
 * This ends for values that contain themselves and stays fast for ones that
 * share parts. It is no recursion, because deep values would overflow the C stack.
 */
typedef struct {
    Heap* heap;
    Pair* pairs;
    int   count;
    int   capacity; /* of `pairs`, a power of 2; there are twice as many slots */
    int*  slots;    /* positions in `pairs` by hash, or -1 */
} Comparison;

static u32 hash_pair(Pair pair) {
    uint64_t bits = (uint64_t)(uintptr_t)pair.a * 31 + (uint64_t)(uintptr_t)pair.b;
    bits *= 0x9E3779B97F4A7C15u;
    return (u32)(bits >> 32);
}

/* Returns the slot that holds the pair's position, or the empty one where it belongs. */
static int* find_slot(const Comparison* c, Pair pair) {
    u32 mask  = (u32)c->capacity * 2 - 1;
    u32 index = hash_pair(pair) & mask;
    while (c->slots[index] != -1) {
        const Pair* other = &c->pairs[c->slots[index]];
        if (other->a == pair.a && other->b == pair.b) break;
        index = (index + 1) & mask;
    }
    return &c->slots[index];
}

static void grow(Comparison* c) {
    int old     = c->capacity;
    c->capacity = GROW_CAPACITY(old);
    c->pairs    = GROW_ARRAY(c->heap, Pair, c->pairs, old, c->capacity);
    c->slots    = GROW_ARRAY(c->heap, int, c->slots, old * 2, c->capacity * 2);
    for (int i = 0; i < c->capacity * 2; i++) c->slots[i] = -1;
    for (int i = 0; i < c->count; i++) *find_slot(c, c->pairs[i]) = i;
}

static bool has_contents(Value value) {
    return IS_LIST(value) || IS_MAP(value) || IS_INSTANCE(value) || IS_VARIANT(value);
}

/* Returns false if the values differ. If that depends on what they hold, it adds the pair. */
static bool compare(Comparison* c, Value a, Value b) {
    if (values_equal(a, b)) return true;
    if (!has_contents(a) || !has_contents(b) || OBJ_TYPE(a) != OBJ_TYPE(b)) return false;
    if (c->count == c->capacity) grow(c);
    Pair pair = {.a = AS_OBJ(a), .b = AS_OBJ(b)};
    int* slot = find_slot(c, pair);
    if (*slot == -1) {
        *slot                = c->count;
        c->pairs[c->count++] = pair;
    }
    return true;
}

static bool compare_values(Comparison* c, const Value* a, const Value* b, int count) {
    for (int i = 0; i < count; i++) {
        if (!compare(c, a[i], b[i])) return false;
    }
    return true;
}

static bool compare_contents(Comparison* c, Pair pair) {
    if (pair.a->type == OBJ_LIST) {
        const ValueArray* a = &((const ObjList*)pair.a)->items;
        const ValueArray* b = &((const ObjList*)pair.b)->items;
        return a->count == b->count && compare_values(c, a->values, b->values, a->count);
    }
    if (pair.a->type == OBJ_INSTANCE) {
        const ObjInstance* a = (const ObjInstance*)pair.a;
        const ObjInstance* b = (const ObjInstance*)pair.b;
        return a->type == b->type && compare_values(c, a->fields, b->fields, a->field_count);
    }
    if (pair.a->type == OBJ_VARIANT) {
        const ObjVariant* a = (const ObjVariant*)pair.a;
        const ObjVariant* b = (const ObjVariant*)pair.b;
        return a->type == b->type && a->index == b->index && compare_values(c, a->values, b->values, a->count);
    }
    const Map* a = &((const ObjMap*)pair.a)->map;
    const Map* b = &((const ObjMap*)pair.b)->map;
    if (a->count != b->count) return false;
    for (int i = 0; i < a->count; i++) { /* in any order */
        const Value* other = map_find(b, a->entries[i].key);
        if (other == NULL || !compare(c, a->entries[i].value, *other)) return false;
    }
    return true;
}

bool contents_equal(Heap* heap, Value a, Value b) {
    Comparison c     = {.heap = heap};
    bool       equal = compare(&c, a, b);
    /* Comparing one pair can add more. */
    for (int i = 0; equal && i < c.count; i++) equal = compare_contents(&c, c.pairs[i]);
    FREE_ARRAY(heap, Pair, c.pairs, c.capacity);
    FREE_ARRAY(heap, int, c.slots, c.capacity * 2);
    return equal;
}
