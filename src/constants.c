#include "constants.h"
#include "memory.h"
#include <string.h>

/* Equal constants have equal hashes: objects are only equal to themselves, and there is one of each string. */
static u32 hash_constant(Value value) {
    uint64_t bits = 0;
    if (IS_NUMBER(value))   memcpy(&bits, &value.as.as_number, sizeof bits);
    else if (IS_OBJ(value)) bits = (uint64_t)(uintptr_t)AS_OBJ(value);
    bits *= 0x9E3779B97F4A7C15u;
    return (u32)(bits >> 32);
}

/* Returns the slot that has the constant's position, or the free one where it belongs. */
static int* find_slot(const ConstantIndex* index, const ValueArray* constants, Value value) {
    u32 mask = (u32)index->capacity - 1;
    u32 i    = hash_constant(value) & mask;
    while (index->slots[i] != -1 && !values_equal(constants->values[index->slots[i]], value)) i = (i + 1) & mask;
    return &index->slots[i];
}

void constant_index_free(Heap* heap, ConstantIndex* index) {
    FREE_ARRAY(heap, int, index->slots, index->capacity);
    *index = (ConstantIndex){0};
}

int constant_index_find(const ConstantIndex* index, const ValueArray* constants, Value value) {
    return index->capacity == 0 ? -1 : *find_slot(index, constants, value);
}

void constant_index_add(Heap* heap, ConstantIndex* index, const ValueArray* constants) {
    int first = constants->count - 1;
    if (constants->count > index->capacity / 2) {
        int capacity = GROW_CAPACITY(index->capacity);
        constant_index_free(heap, index);
        index->slots    = ALLOCATE(heap, int, capacity);
        index->capacity = capacity;
        for (int i = 0; i < capacity; i++) index->slots[i] = -1;
        first = 0;
    }
    for (int i = first; i < constants->count; i++) *find_slot(index, constants, constants->values[i]) = i;
}
