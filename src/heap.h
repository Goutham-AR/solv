#ifndef SOLV_HEAP_H
#define SOLV_HEAP_H

#include "common.h"
#include "memory.h"
#include "table.h"
#include "value.h"

/*
 * Something that uses objects while the program runs, such as the VM's stack.
 * `mark` calls heap_mark_value() or heap_mark_object() on each of them.
 */
typedef struct RootSource {
    void (*mark)(Heap* heap, void* owner);
    void*              owner;
    struct RootSource* next;
} RootSource;

/*
 * Owns every object created through it. An object that no root source leads to
 * is freed by a garbage collection, which can start whenever an object is
 * created: until something marked holds a new object, create no other one.
 */
struct Heap {
    Obj*        objects;
    Table       strings; /* interned strings, so equal strings are the same object */
    RootSource* roots;
    size_t      bytes_allocated; /* by reallocate(), for objects and for all other memory */
    size_t      next_collection; /* the number of bytes that starts one */
    /* Marked objects whose own references haven't been marked yet */
    Obj**       gray;
    int         gray_count;
    int         gray_capacity;
};

void heap_init(Heap* heap);
/* Frees all objects. Any other memory from this heap must have been freed before. */
void heap_free(Heap* heap);

/* `source` must stay valid until it is removed. The last one added is removed first. */
void heap_add_roots(Heap* heap, RootSource* source);
void heap_remove_roots(Heap* heap, RootSource* source);

void heap_mark_value(Heap* heap, Value value);
void heap_mark_object(Heap* heap, Obj* object); /* NULL is allowed */
void heap_mark_table(Heap* heap, const Table* table);

/* Adds an object to the heap, after a garbage collection if it is time for one. */
Obj* heap_allocate_object(Heap* heap, size_t size, ObjType type);

#endif /* SOLV_HEAP_H */
