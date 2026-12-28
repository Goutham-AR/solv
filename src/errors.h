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

struct TypeError;

/*
 * Where the errors of a program go in place of stderr: the language server collects them.
 * The messages and their places are the same either way. `source` is the program's text,
 * and `path` that of its module, or NULL for the main file.
 */
typedef struct {
    /* One found before the types are checked, by the parser or the code generator. */
    void (*error)(void* context, const char* source, const char* path, const Error* error);
    /* One that the type checker found, or a `use` that leads nowhere. `line` counts from 1. */
    void (*type_error)(void* context, const char* source, const char* path, const struct TypeError* error, int line);
    void* context;
} Reporter;

/* Prints the errors, or passes them on to `reporter` if it isn't NULL. */
void error_list_report(const ErrorList* list, const char* source, const char* path, const Reporter* reporter);

#endif /* SOLV_ERRORS_H */
