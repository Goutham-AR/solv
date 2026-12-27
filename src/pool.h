#ifndef SOLV_POOL_H
#define SOLV_POOL_H

#include "common.h"
#include "memory.h"

/* Memory for things of any size that are all freed at once. */
typedef struct {
    Heap*             heap; /* only to count the memory */
    struct PoolBlock* blocks;
} Pool;

void  pool_init(Pool* pool, Heap* heap);
void  pool_free(Pool* pool);
void* pool_add(Pool* pool, size_t size); /* all bytes are zero */

#define POOL_ARRAY(pool, type, count) ((type*)pool_add(pool, sizeof(type) * (size_t)(count)))
#define POOL_NEW(pool, type)          POOL_ARRAY(pool, type, 1)

/* A string in a pool that can grow. */
typedef struct {
    Pool* pool;
    char* chars; /* ends with a '\0', but NULL as long as nothing was added */
    int   length;
    int   capacity;
} Text;

void text_add(Text* text, const char* chars, int length);
void text_add_string(Text* text, const char* string);
void text_add_number(Text* text, int number);

#endif /* SOLV_POOL_H */
