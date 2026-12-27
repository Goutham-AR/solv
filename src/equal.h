#ifndef SOLV_EQUAL_H
#define SOLV_EQUAL_H

#include "common.h"
#include "value.h"

/*
 * What `==` does in a program: lists, maps, structs and enums are equal if what
 * they hold is, and anything else as in values_equal(). `heap` only provides memory.
 */
bool contents_equal(Heap* heap, Value a, Value b);

#endif /* SOLV_EQUAL_H */
