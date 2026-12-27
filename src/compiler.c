#include "compiler.h"
#include "checker.h"
#include "codegen.h"
#include "parser.h"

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

ObjFunction* compile(Heap* heap, const char* source) {
    KnownErrors  known = {0};
    ErrorList    errors; /* all, in the order of the source */
    ObjFunction* script;
    while (true) {
        NodeArena arena;
        node_arena_init(&arena, heap);
        ErrorList found = {0};
        errors          = (ErrorList){0};

        const Node* program = parse(&arena, source, &known.known, &errors);
        script              = generate(heap, program, errors.count == 0, &found);
        node_arena_free(&arena);

        bool complete = update_known_errors(&known, &found);
        error_list_free(heap, &found);
        if (complete) break;
        error_list_free(heap, &errors);
    }
    if (errors.count > 0) script = NULL;
    error_list_print(&errors);
    error_list_free(heap, &errors);
    error_list_free(heap, &known.known);
    return script;
}

bool check_program(Heap* heap, const char* source) {
    if (compile(heap, source) == NULL) return false;

    NodeArena   arena;
    ErrorList   known  = {0};
    ErrorList   errors = {0}; /* there are none, or it wouldn't have compiled */
    node_arena_init(&arena, heap);
    const Node* program = parse(&arena, source, &known, &errors);
    bool        correct = check_types(heap, program, source);
    node_arena_free(&arena);
    return correct;
}
