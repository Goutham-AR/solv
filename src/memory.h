#ifndef SOLV_MEMORY_H
#define SOLV_MEMORY_H

#include "common.h"
#include <stdlib.h>

/* Full definition in heap.h */
typedef struct Heap Heap;

/* Allocates, resizes or frees (`new_size` 0) memory, and counts it towards `heap`. */
void* reallocate(Heap* heap, void* ptr, size_t old_size, size_t new_size);

#define GROW_CAPACITY(cap) ((cap) < 8 ? 8 : (cap) * 2)

#define GROW_ARRAY(heap, type, ptr, old_count, new_count) \
    ((type*)reallocate(heap, ptr, sizeof(type) * (size_t)(old_count), sizeof(type) * (size_t)(new_count)))

#define FREE_ARRAY(heap, type, ptr, old_count) \
    reallocate(heap, ptr, sizeof(type) * (size_t)(old_count), 0)

#define ALLOCATE(heap, type, count) \
    ((type*)reallocate(heap, NULL, 0, sizeof(type) * (size_t)(count)))

#endif /* SOLV_MEMORY_H */
