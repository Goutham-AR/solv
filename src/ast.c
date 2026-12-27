#include <string.h>

#include "ast.h"

#define NODES_PER_BLOCK 64

typedef struct NodeBlock {
    struct NodeBlock* next;
    int               count;
    Node              nodes[NODES_PER_BLOCK];
} NodeBlock;

void node_arena_init(NodeArena* arena, Heap* heap) {
    arena->heap   = heap;
    arena->blocks = NULL;
}

void node_arena_free(NodeArena* arena) {
    NodeBlock* block = arena->blocks;
    while (block != NULL) {
        NodeBlock* next = block->next;
        FREE_ARRAY(arena->heap, NodeBlock, block, 1);
        block = next;
    }
    arena->blocks = NULL;
}

Node* node_arena_add(NodeArena* arena, NodeType type) {
    if (arena->blocks == NULL || arena->blocks->count == NODES_PER_BLOCK) {
        NodeBlock* block = ALLOCATE(arena->heap, NodeBlock, 1);
        block->next      = arena->blocks;
        block->count     = 0;
        arena->blocks    = block;
    }
    Node* node = &arena->blocks->nodes[arena->blocks->count++];
    *node      = (Node){.type = type};
    return node;
}

void node_list_add(NodeList* list, Node* node) {
    if (list->last == NULL) list->first      = node;
    else                    list->last->next = node;
    list->last = node;
    list->count++;
}

bool token_is(const Token* token, const char* word) {
    return token->length == (int)strlen(word) && memcmp(token->start, word, (size_t)token->length) == 0;
}

bool is_underscore(const Token* name) { return token_is(name, "_"); }

bool arm_fits_all(const Node* arm) {
    NodeType pattern = arm->as.arm.pattern->type;
    return arm->as.arm.condition == NULL &&
           (pattern == NODE_ANY_PATTERN || pattern == NODE_NAME_PATTERN);
}
