#ifndef SOLV_COMPILER_H
#define SOLV_COMPILER_H

#include "common.h"
#include "ast.h"
#include "checker.h"
#include "globals.h"
#include "object.h"

/* A program that has been accepted, in the REPL a line. The checker still needs its text and its tree. */
typedef struct {
    char*       source;
    NodeArena   arena;
    const Node* tree;
} Program;

/*
 * The programs that are compiled for one VM. In the REPL, each can use what those
 * before it have defined. Otherwise there is only one.
 */
typedef struct {
    Globals  globals;
    bool     is_repl;
    Checker* checker;  /* knows the types of `programs`, or NULL after a type error */
    Program* programs; /* always empty outside of the REPL */
    int      count;
    int      capacity;
} Session;

void session_init(Session* session, Heap* heap, bool is_repl);
void session_free(Session* session);

/*
 * Compiles a program and checks its types. Returns the top-level script as a function
 * owned by the heap, or NULL after printing errors. Such a program changes nothing for
 * later ones. Nothing marks the function yet, so the caller has to before creating
 * another object.
 */
ObjFunction* session_compile(Session* session, const char* source);

#endif /* SOLV_COMPILER_H */
