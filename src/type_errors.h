#ifndef SOLV_TYPE_ERRORS_H
#define SOLV_TYPE_ERRORS_H

#include "common.h"
#include "errors.h"
#include "memory.h"

/* An error that the type checker found. It is shown with the line it is on. */
typedef struct TypeError {
    const char* start; /* the part of the source to mark */
    int         length;
    int         number; /* how many were found before it */
    const char* message;
    /* A function that the message is about, whose code may not have been checked yet when it was found. */
    struct Function* about;
    bool             asks_for_result; /* it says that the result of `about` needs a written type */
} TypeError;

typedef struct {
    TypeError* items;
    int        count;
    int        capacity;
} TypeErrorList;

void type_error_list_add(Heap* heap, TypeErrorList* list, TypeError error);
void type_error_list_free(Heap* heap, TypeErrorList* list);

/*
 * Prints them in the order of the source, each only once, or passes them on to `reporter`
 * if it isn't NULL. This sorts the list. `path` is that of a module, or NULL.
 */
void type_error_list_print(TypeErrorList* list, const char* source, const char* path, const Reporter* reporter);

#endif /* SOLV_TYPE_ERRORS_H */
