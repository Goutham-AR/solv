#ifndef SOLV_ERRORS_H
#define SOLV_ERRORS_H

#include "common.h"
#include "memory.h"
#include "scanner.h"

/* An error in a program that is being compiled. */
typedef struct {
    Token       token;         /* where it is */
    const char* message;       /* a string literal */
    bool        hides_another; /* see parse() */
} Error;

typedef struct {
    Error* items;
    int    count;
    int    capacity;
} ErrorList;

void error_list_add(Heap* heap, ErrorList* list, Token token, const char* message);
void error_list_free(Heap* heap, ErrorList* list);
bool errors_equal(const Error* a, const Error* b); /* the same error in the same place */
void error_list_print(const ErrorList* list, const char* path); /* the path of a module, or NULL */

#endif /* SOLV_ERRORS_H */
