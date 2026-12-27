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
    Table      current; /* the names of all programs so far, each to an ObjGlobal */
    Table      added;   /* the same for the program that is being compiled, whose names come first */
    RootSource roots;
} Globals;

/* It can't be moved after that, because the heap points at it. */
void globals_init(Globals* globals, Heap* heap);
void globals_free(Globals* globals);

/* Makes new variables for all names that a program defines, in place of those of the last one. */
void globals_start(Globals* globals, const Node* program);

/* From now on, all later programs see the variables of this one, too. */
void globals_accept(Globals* globals);

/* The variable with a name. If there is none, this makes one that is never defined. */
ObjGlobal* globals_find(Globals* globals, const char* name, int length);

#endif /* SOLV_GLOBALS_H */
