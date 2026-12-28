#include "errors.h"

void error_list_add(Heap* heap, ErrorList* list, Token token, const char* message) {
    if (list->count == list->capacity) {
        int old        = list->capacity;
        list->capacity = GROW_CAPACITY(old);
        list->items    = GROW_ARRAY(heap, Error, list->items, old, list->capacity);
    }
    list->items[list->count++] = (Error){.token = token, .message = message};
}

void error_list_free(Heap* heap, ErrorList* list) {
    FREE_ARRAY(heap, Error, list->items, list->capacity);
    *list = (ErrorList){0};
}

bool errors_equal(const Error* a, const Error* b) {
    return a->token.start == b->token.start && a->message == b->message;
}

void error_list_print(const ErrorList* list, const char* path) {
    for (int i = 0; i < list->count; i++) {
        const Token* token = &list->items[i].token;
        fprintf(stderr, "[line %d", token->line);
        if (path != NULL) fprintf(stderr, " of %s", path);
        fprintf(stderr, "] Error");
        if (token->type == TokenEof) {
            fprintf(stderr, " at end");
        } else if (token->type != TokenError) {
            fprintf(stderr, " at '%.*s'", token->length, token->start);
        }
        fprintf(stderr, ": %s\n", list->items[i].message);
    }
}

void error_list_report(const ErrorList* list, const char* source, const char* path, const Reporter* reporter) {
    if (reporter == NULL) {
        error_list_print(list, path);
        return;
    }
    for (int i = 0; i < list->count; i++) reporter->error(reporter->context, source, path, &list->items[i]);
}
