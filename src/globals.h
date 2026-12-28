#ifndef SOLV_GLOBALS_H
#define SOLV_GLOBALS_H

#include "common.h"
#include "ast.h"
#include "object.h"
#include "table.h"

/*
 * What the names at the top level stand for. Compiled code refers to the variables
 * themselves, so a program that defines a name again makes a new variable, and older
 * functions keep the old one for as long as they exist.
 */
typedef struct {
    Heap*      heap;
    /*
     * In these tables, a name has an ObjGlobal, or if it is that of a module, its number
     * in `modules`.
     */
    Table      built_in;
    Table      current; /* the names of all lines in the REPL so far */
    Table      added;   /* the same for the program that is being compiled, whose names come first */
    Table*     modules; /* what each file that others use defines */
    int        module_count;
    int        module_capacity;
    ObjString* path;    /* of the file that is being compiled if it is a module, or NULL */
    bool       in_library; /* whether that is a module of the standard library */
    RootSource roots;
} Globals;

/* It can't be moved after that, because the heap points at it. */
void globals_init(Globals* globals, Heap* heap);
void globals_free(Globals* globals);

/* From now on, every program sees the variables that globals_find() has made so far. */
void globals_accept_built_in(Globals* globals);

/*
 * Makes new variables for all names that a program defines, in place of those of the last
 * one, and finds what its `use` lines stand for. `path` is that of a module, which doesn't
 * see the names of the REPL, or NULL.
 */
void globals_start(Globals* globals, const Node* program, const char* path);

/* From now on, all later programs see the variables of this one, too. */
void globals_accept(Globals* globals);

/* Adds a module without any names and returns its number. */
int globals_add_module(Globals* globals);

/* Makes the variables of the program that was compiled last those of the module with this number. */
void globals_accept_module(Globals* globals, int module);

/* Takes back the last modules, until there are only `count`. */
void globals_drop_modules(Globals* globals, int count);

/* The variable with a name. If there is none, this makes one that is never defined. */
ObjGlobal* globals_find(Globals* globals, const char* name, int length);

/* The number of the module that a name stands for in the program, or NO_MODULE. */
int globals_find_module(Globals* globals, const char* name, int length);

/* The same as globals_find() for a variable of a module. */
ObjGlobal* globals_find_in(Globals* globals, int module, const char* name, int length);

#endif /* SOLV_GLOBALS_H */
