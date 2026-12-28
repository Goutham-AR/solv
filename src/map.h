#ifndef SOLV_MAP_H
#define SOLV_MAP_H

#include "common.h"
#include "memory.h"
#include "value.h"

typedef struct {
    Value key;
    Value value;
} MapEntry;

/*
 * The hash table behind maps in programs. Unlike Table, it takes several types
 * of keys and remembers the order they were added in: `entries` is a plain array
 * in that order, and `slots` finds a key's position in it by hash.
 */
typedef struct {
    int       count;
    int       capacity; /* of `entries`; there are twice as many slots */
    MapEntry* entries;
    int*      slots;    /* positions in `entries`, or -1 */
} Map;

void map_init(Map* map);
void map_free(Heap* heap, Map* map);

/* Whether a value can be a key: a string, a boolean or a number other than NaN. */
bool   map_is_key(Value value);
/* Return NULL if there is no such key. All keys given must pass map_is_key(). */
Value* map_find(const Map* map, Value key);
void   map_set(Heap* heap, Map* map, Value key, Value value);
/* Takes a key out, and keeps the order of the others. Returns whether it was there, and then its value. */
bool   map_remove(Map* map, Value key, Value* value);

#endif /* SOLV_MAP_H */
