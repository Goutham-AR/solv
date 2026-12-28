#ifndef SOLV_CHECKER_H
#define SOLV_CHECKER_H

#include "common.h"
#include "ast.h"
#include "errors.h"

/* A program that is being compiled or has been accepted: a file, or in the REPL a line. */
typedef struct {
    char*       source;
    NodeArena   arena;
    const Node* tree;
    int         module; /* the number of a file that others use, or NO_MODULE */
    const char* name;   /* of the module, as in "games.chess", or NULL */
    const char* path;   /* of its file, or NULL */
    bool        in_library; /* whether it is a module of the standard library, see library.h */
} Program;

/* What is known about the types of the programs so far, which are the files and the lines in the REPL. */
typedef struct Checker Checker;

Checker* checker_new(Heap* heap, bool is_repl);
void     checker_free(Checker* c);

struct Index;

/* For the language server: where the mistakes go in place of stderr, and an index that learns what names stand for. */
void checker_watch(Checker* c, const Reporter* reporter, struct Index* index);

/*
 * Checks the types in a program that compiles without errors, without running it.
 * Prints all mistakes. Only if there are none does it return true: then no type
 * error can show up when the program runs.
 *
 * All modules that a program uses have to come before it, in the order of their
 * numbers. The source and tree must stay valid as long as the checker is used. After
 * a mistake, it can only check the files that are left, to find those in them, too.
 */
bool checker_add(Checker* c, const Program* program);

#endif /* SOLV_CHECKER_H */
