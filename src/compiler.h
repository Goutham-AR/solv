#ifndef SOLV_COMPILER_H
#define SOLV_COMPILER_H

#include "common.h"
#include "object.h"

/*
 * Returns the top-level script as a function owned by `heap`, or NULL after
 * printing errors. Nothing marks it yet, so the caller has to before creating
 * another object.
 */
ObjFunction* compile(Heap* heap, const char* source);

#endif /* SOLV_COMPILER_H */
