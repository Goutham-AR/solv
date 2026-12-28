#include "map.h"
#include "object.h"
#include <string.h>

void map_init(Map* map) {
    map->count    = 0;
    map->capacity = 0;
    map->entries  = NULL;
    map->slots    = NULL;
}

void map_free(Heap* heap, Map* map) {
    FREE_ARRAY(heap, MapEntry, map->entries, map->capacity);
    FREE_ARRAY(heap, int,      map->slots,   map->capacity * 2);
    map_init(map);
}

bool map_is_key(Value value) {
    if (IS_NUMBER(value)) return AS_NUMBER(value) == AS_NUMBER(value); /* NaN equals nothing, itself included */
    return IS_BOOL(value) || IS_STRING(value);
}

/* Equal keys have equal hashes. */
static u32 hash_key(Value key) {
    if (IS_STRING(key)) return AS_STRING(key)->hash;
    if (IS_BOOL(key))   return AS_BOOL(key) ? 1 : 2;
    double   number = AS_NUMBER(key) + 0.0; /* turns -0 into 0, which it equals */
    uint64_t bits;
    memcpy(&bits, &number, sizeof(bits));
    /* Whole numbers differ only in their high bits, so mix those into the low ones. */
    bits ^= bits >> 32;
    bits *= 0x9E3779B97F4A7C15u;
    return (u32)(bits >> 32);
}

/* Returns the slot that holds the key's position, or the empty one where it belongs. */
static int* find_slot(const Map* map, Value key) {
    u32 mask  = (u32)map->capacity * 2 - 1; /* the capacity is a power of 2 */
    u32 index = hash_key(key) & mask;
    while (map->slots[index] != -1 && !values_equal(map->entries[map->slots[index]].key, key))
        index = (index + 1) & mask;
    return &map->slots[index];
}

static void grow(Heap* heap, Map* map) {
    int old       = map->capacity;
    map->capacity = GROW_CAPACITY(old);
    map->entries  = GROW_ARRAY(heap, MapEntry, map->entries, old, map->capacity);
    map->slots    = GROW_ARRAY(heap, int, map->slots, old * 2, map->capacity * 2);
    for (int i = 0; i < map->capacity * 2; i++) map->slots[i] = -1;
    for (int i = 0; i < map->count; i++) *find_slot(map, map->entries[i].key) = i;
}

Value* map_find(const Map* map, Value key) {
    if (map->count == 0) return NULL;
    int position = *find_slot(map, key);
    return position == -1 ? NULL : &map->entries[position].value;
}

bool map_remove(Map* map, Value key, Value* value) {
    if (map->count == 0) return false;
    int position = *find_slot(map, key);
    if (position == -1) return false;
    *value = map->entries[position].value;
    map->count--;
    memmove(&map->entries[position], &map->entries[position + 1], sizeof(MapEntry) * (size_t)(map->count - position));
    /* All later positions have changed, so the slots are made again. */
    for (int slot = 0; slot < map->capacity * 2; slot++) map->slots[slot] = -1;
    for (int entry = 0; entry < map->count; entry++) *find_slot(map, map->entries[entry].key) = entry;
    return true;
}

void map_set(Heap* heap, Map* map, Value key, Value value) {
    Value* existing = map_find(map, key);
    if (existing != NULL) {
        *existing = value;
        return;
    }
    if (map->count == map->capacity) grow(heap, map);
    *find_slot(map, key)       = map->count;
    map->entries[map->count++] = (MapEntry){.key = key, .value = value};
}
