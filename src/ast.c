#include <string.h>

#include "ast.h"

/* A block has room for as many nodes as all before it, so a short line in the REPL takes little memory. */
#define FIRST_BLOCK 8
#define BLOCK_MAX   128

typedef struct NodeBlock {
    struct NodeBlock* next;
    int               count;
    int               capacity;
    Node              nodes[];
} NodeBlock;

static size_t block_size(int capacity) { return sizeof(NodeBlock) + (size_t)capacity * sizeof(Node); }

void node_arena_init(NodeArena* arena, Heap* heap) {
    arena->heap   = heap;
    arena->blocks = NULL;
}

void node_arena_free(NodeArena* arena) {
    NodeBlock* block = arena->blocks;
    while (block != NULL) {
        NodeBlock* next = block->next;
        reallocate(arena->heap, block, block_size(block->capacity), 0);
        block = next;
    }
    arena->blocks = NULL;
}

Node* node_arena_add(NodeArena* arena, NodeType type) {
    if (arena->blocks == NULL || arena->blocks->count == arena->blocks->capacity) {
        int        last     = arena->blocks != NULL ? arena->blocks->capacity : 0;
        int        capacity = last == 0 ? FIRST_BLOCK : last < BLOCK_MAX ? last * 2 : BLOCK_MAX;
        NodeBlock* block    = reallocate(arena->heap, NULL, 0, block_size(capacity));
        block->next         = arena->blocks;
        block->count        = 0;
        block->capacity     = capacity;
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

bool defines_name(const Node* node) {
    return node->type == NODE_DEF_VARIABLE || node->type == NODE_DEF_FUNCTION || node->type == NODE_STRUCT ||
           node->type == NODE_ENUM;
}
