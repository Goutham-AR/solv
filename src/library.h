#ifndef SOLV_LIBRARY_H
#define SOLV_LIBRARY_H

#include "common.h"
#include "object.h"

/*
 * The standard library: the modules in the folder std, which a program gets with
 * `use std.name`. They are written in Solv and built into solv. A function of theirs
 * that ends with ';' in place of a body is written in C, see parse_library().
 */

/* The source of a module, as in "math" for std.math, or NULL if there is none. */
const char* library_source(const char* name);

/* The name of a module, as in "math" for std.math, by its number from 0, or NULL after the last. */
const char* library_module(int number);

/* All modules, as in "std.files, std.lists and std.math", for messages. */
const char* library_names(void);

/*
 * The C function for one that ends with ';' in the module of the file `path`, as in
 * "std.math", or NULL if there is none.
 */
NativeFn library_function(const char* path, const char* name);

/* What came after the name of the program, for std.system.args(). */
void library_set_arguments(int count, char** arguments);

#endif /* SOLV_LIBRARY_H */
