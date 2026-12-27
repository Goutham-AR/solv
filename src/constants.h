#ifndef SOLV_CONSTANTS_H
#define SOLV_CONSTANTS_H

#include "common.h"
#include "value.h"

/*
 * Finds the constants of a function while its code is generated, so that equal
 * ones share a place. Without this, a function with n of them would take n * n steps.
 */
typedef struct {
    int* slots;    /* a position in the function's constants, or -1 */
    int  capacity; /* a power of two, or 0 */
} ConstantIndex;

void constant_index_free(Heap* heap, ConstantIndex* index);
/* Returns the position of a constant that equals `value`, or -1. */
int  constant_index_find(const ConstantIndex* index, const ValueArray* constants, Value value);
/* Has to be called for each constant after it was added as the last one. */
void constant_index_add(Heap* heap, ConstantIndex* index, const ValueArray* constants);

#endif /* SOLV_CONSTANTS_H */
