#ifndef SOLV_CODEGEN_H
#define SOLV_CODEGEN_H

#include "common.h"
#include "ast.h"
#include "errors.h"
#include "globals.h"
#include "object.h"

/*
 * Compiles a program to a function owned by the heap of `globals`. Nothing marks it yet, so the
 * caller has to before creating another object. Errors that only show here, such
 * as too many constants, are added to `errors`, in the order of the source. The
 * result is of no use after any error, but a tree in which parse() found one is
 * fine: `parsed` is false for it. The names that the program defines are only there
 * for later ones after globals_accept() or, for a module, globals_accept_module().
 * `path` is that of a module, which stack traces show, or NULL.
 */
ObjFunction* generate(Globals* globals, const Node* program, const char* path, bool parsed, ErrorList* errors);

#endif /* SOLV_CODEGEN_H */
