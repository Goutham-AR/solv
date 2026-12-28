#ifndef SOLV_COMPILER_H
#define SOLV_COMPILER_H

#include "common.h"
#include "ast.h"
#include "checker.h"
#include "globals.h"
#include "modules.h"
#include "object.h"

/* A file that others use. */
typedef struct {
    char*  name;       /* of the first `use` that has found it, as in "games.chess" */
    char*  path;       /* as it was opened, for messages */
    FileId id;
    bool   is_loading; /* it isn't read to the end, because what it uses comes first */
    int    used_by;    /* then: the module that needs it, or NO_MODULE for the main file */
} Module;

/* What a `use` can say to get a module. Different paths can lead to the same file. */
typedef struct {
    char* name;
    int   module;
} ModuleName;

/*
 * The programs that are compiled for one VM. In the REPL, each can use what those
 * before it have defined. Otherwise there is only one. The modules that it uses, and
 * those that these use, come before it.
 */
typedef struct {
    Globals       globals;
    bool          is_repl;
    Checker*      checker;  /* knows the types of `programs`, or NULL after a type error */
    Program*      programs; /* always empty outside of the REPL, unless one is being compiled */
    int           count;
    int           capacity;
    char*         folder;   /* the one that all paths start at, in front of a name */
    FileId        main;     /* the main file */
    bool          has_main;
    Module*       modules;  /* by their number */
    int           module_count;
    int           module_capacity;
    ModuleName*   names;
    int           name_count;
    int           name_capacity;
    ObjFunction** scripts;  /* of the last program: those of new modules, in the order in which they must run, and its own */
    int           script_count;
    int           script_capacity;
    RootSource    roots;
    /* How much of these there was before the last program. */
    int           old_count;
    int           old_module_count;
    int           old_name_count;
    bool          is_last_new; /* whether the names of the last program can still be taken back */
} Session;

void session_init(Session* session, Heap* heap, bool is_repl);
void session_free(Session* session);

/* Sets the main file, whose folder all modules are looked for in. Without one, that is the current folder. */
void session_open(Session* session, const char* path);

/*
 * Compiles a program with all modules that it uses and checks their types. Returns the
 * top-level script as a function owned by the heap, or NULL after printing errors. Such
 * a program changes nothing for later ones. `scripts` keeps the function until the next
 * program, together with those of the modules, which have to run before it.
 */
ObjFunction* session_compile(Session* session, const char* source);

/* Forgets the last program and its new modules, because one of these had an error when it ran. */
void session_undo(Session* session);

#endif /* SOLV_COMPILER_H */
