#include "pool.h"
#include <string.h>

#define BLOCK_SIZE 8192

typedef struct PoolBlock {
    struct PoolBlock* next;
    size_t            size; /* of the data after this header */
    size_t            used;
} PoolBlock;

/* The header, and each thing in a block, takes a multiple of this. */
#define ALIGNMENT      _Alignof(max_align_t)
#define ALIGNED(size)  (((size) + ALIGNMENT - 1) / ALIGNMENT * ALIGNMENT)
#define HEADER_SIZE    ALIGNED(sizeof(PoolBlock))

void pool_init(Pool* pool, Heap* heap) {
    pool->heap   = heap;
    pool->blocks = NULL;
}

void pool_free(Pool* pool) {
    PoolBlock* block = pool->blocks;
    while (block != NULL) {
        PoolBlock* next = block->next;
        reallocate(pool->heap, block, HEADER_SIZE + block->size, 0);
        block = next;
    }
    pool->blocks = NULL;
}

void* pool_add(Pool* pool, size_t size) {
    size             = ALIGNED(size);
    PoolBlock* block = pool->blocks;
    if (block == NULL || block->size - block->used < size) {
        size_t block_size = size > BLOCK_SIZE ? size : BLOCK_SIZE;
        block        = reallocate(pool->heap, NULL, 0, HEADER_SIZE + block_size);
        block->next  = pool->blocks;
        block->size  = block_size;
        block->used  = 0;
        pool->blocks = block;
    }
    void* result = (char*)block + HEADER_SIZE + block->used;
    block->used += size;
    return memset(result, 0, size);
}

void text_add(Text* text, const char* chars, int length) {
    if (text->length + length >= text->capacity) {
        int capacity = GROW_CAPACITY(text->length + length);
        char* grown  = POOL_ARRAY(text->pool, char, capacity);
        if (text->length > 0) memcpy(grown, text->chars, (size_t)text->length);
        text->chars    = grown;
        text->capacity = capacity;
    }
    memcpy(text->chars + text->length, chars, (size_t)length);
    text->length += length;
    text->chars[text->length] = '\0';
}

void text_add_string(Text* text, const char* string) { text_add(text, string, (int)strlen(string)); }

void text_add_number(Text* text, int number) {
    char digits[16];
    text_add(text, digits, snprintf(digits, sizeof digits, "%d", number));
}
