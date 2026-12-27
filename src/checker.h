#ifndef SOLV_CHECKER_H
#define SOLV_CHECKER_H

#include "common.h"
#include "ast.h"

/* What is known about the types of the programs so far, which are the lines in the REPL. */
typedef struct Checker Checker;

Checker* checker_new(Heap* heap, bool is_repl);
void     checker_free(Checker* c);

/*
 * Checks the types in a program that compiles without errors, without running it.
 * Prints all mistakes. Only if there are none does it return true: then no type
 * error can show up when the program runs.
 *
 * `program` and `source` must stay valid as long as the checker is used. After a
 * mistake, it can't check any more programs.
 */
bool checker_add(Checker* c, const Node* program, const char* source);

#endif /* SOLV_CHECKER_H */
