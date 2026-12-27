#include "compiler.h"
#include "codegen.h"
#include "parser.h"
#include <string.h>

/*
 * Some errors, such as a second variable with the same name, are only found when
 * the code is generated, after the parser is done. But the parser has to know
 * them, because what it skips and reports after an error depends on it. So if
 * there are any, the source is parsed again with them, until they are all certain.
 *
 * The errors found after a new one may be wrong, because the parser didn't know
 * of that one. If they are found again when it does, they are right, with one
 * exception: a wrong error that hides one of the parser's own would confirm itself.
 */
typedef struct {
    ErrorList known;   /* what the generator has found */
    int       certain; /* how many of them, from the first, are certainly right */
} KnownErrors;

/* Compares the known errors with those `found` with them. Returns whether they are complete. */
static bool update_known_errors(KnownErrors* errors, ErrorList* found) {
    ErrorList* known = &errors->known;
    int        i     = errors->certain;
    while (i < known->count && i < found->count && !known->items[i].hides_another &&
           errors_equal(&known->items[i], &found->items[i]))
        i++;
    errors->certain = i;

    if (i < known->count) {
        known->count = i; /* to find out what comes next without the uncertain ones */
        return false;
    }
    if (i == found->count) return true;

    /* The first new error is right, and the next pass tells about the others. */
    errors->certain  = i + 1;
    ErrorList before = *known;
    *known           = *found;
    *found           = before;
    return false;
}

/* Finds and prints all errors that show without the types. Returns the tree of the program, or NULL if there are any. */
static const Node* parse_program(Globals* globals, NodeArena* arena, const char* source) {
    Heap*       heap  = globals->heap;
    KnownErrors known = {0};
    ErrorList   errors; /* all, in the order of the source */
    const Node* program;
    while (true) {
        ErrorList found = {0};
        errors          = (ErrorList){0};
        program         = parse(arena, source, &known.known, &errors);
        generate(globals, program, errors.count == 0, &found);

        bool complete = update_known_errors(&known, &found);
        error_list_free(heap, &found);
        if (complete) break;
        error_list_free(heap, &errors);
        node_arena_free(arena);
    }
    if (errors.count > 0) program = NULL;
    error_list_print(&errors);
    error_list_free(heap, &errors);
    error_list_free(heap, &known.known);
    return program;
}

/* ── Sessions ── */

void session_init(Session* session, Heap* heap, bool is_repl) {
    *session = (Session){.is_repl = is_repl};
    globals_init(&session->globals, heap);
}

static void free_program(Heap* heap, Program* program) {
    node_arena_free(&program->arena);
    FREE_ARRAY(heap, char, program->source, strlen(program->source) + 1);
}

static void forget_types(Session* session) {
    if (session->checker != NULL) checker_free(session->checker);
    session->checker = NULL;
}

void session_free(Session* session) {
    Heap* heap = session->globals.heap;
    forget_types(session);
    for (int i = 0; i < session->count; i++) free_program(heap, &session->programs[i]);
    FREE_ARRAY(heap, Program, session->programs, session->capacity);
    globals_free(&session->globals);
}

/*
 * Checks a program after all before it. An error can leave anything behind in the
 * checker, so after one, the next program gets a new checker that goes through those
 * before it again.
 */
static bool check_program(Session* session, const Program* program) {
    if (session->checker == NULL) {
        session->checker = checker_new(session->globals.heap, session->is_repl);
        for (int i = 0; i < session->count; i++)
            checker_add(session->checker, session->programs[i].tree, session->programs[i].source);
    }
    if (checker_add(session->checker, program->tree, program->source)) return true;
    forget_types(session);
    return false;
}

static void keep_program(Session* session, Program program) {
    if (session->count == session->capacity) {
        int old           = session->capacity;
        session->capacity = GROW_CAPACITY(old);
        session->programs = GROW_ARRAY(session->globals.heap, Program, session->programs, old, session->capacity);
    }
    session->programs[session->count++] = program;
}

ObjFunction* session_compile(Session* session, const char* source) {
    Heap*   heap    = session->globals.heap;
    size_t  size    = strlen(source) + 1;
    Program program = {.source = ALLOCATE(heap, char, size)};
    memcpy(program.source, source, size);
    node_arena_init(&program.arena, heap);

    ObjFunction* script = NULL;
    program.tree        = parse_program(&session->globals, &program.arena, program.source);
    if (program.tree != NULL && check_program(session, &program)) {
        ErrorList errors = {0}; /* there are none, or parse_program() would have found them */
        script           = generate(&session->globals, program.tree, true, &errors);
        globals_accept(&session->globals);
        if (session->is_repl) {
            keep_program(session, program);
            return script;
        }
        forget_types(session);
    }
    free_program(heap, &program);
    return script;
}
