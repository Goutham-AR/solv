#ifndef SOLV_CODEGEN_H
#define SOLV_CODEGEN_H

#include "common.h"
#include "ast.h"
#include "errors.h"
#include "object.h"

/*
 * Compiles a program to a function owned by `heap`. Nothing marks it yet, so the
 * caller has to before creating another object. Errors that only show here, such
 * as too many constants, are added to `errors`, in the order of the source. The
 * result is of no use after any error, but a tree in which parse() found one is
 * fine: `parsed` is false for it.
 */
ObjFunction* generate(Heap* heap, const Node* program, bool parsed, ErrorList* errors);

#endif /* SOLV_CODEGEN_H */
