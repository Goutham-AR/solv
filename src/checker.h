#ifndef SOLV_CHECKER_H
#define SOLV_CHECKER_H

#include "common.h"
#include "ast.h"

/*
 * Checks the types in a program that compiles without errors, without running it.
 * Prints all mistakes, and also each part that it can't check yet. Only if there
 * are neither does it return true: no type error can show up when the program runs.
 */
bool check_types(Heap* heap, const Node* program, const char* source);

#endif /* SOLV_CHECKER_H */
