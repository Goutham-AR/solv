#include "compiler.h"
#include "codegen.h"
#include "index.h"
#include "library.h"
#include "parser.h"
#include "type_errors.h"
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

/* ── Modules ── */

/* The parts of a path with '.' between them, as in "games.chess". */
static Text joined_path(Pool* pool, const Node* use) {
    Text text = {.pool = pool};
    for (const Node* part = use->as.use.path.first; part != NULL; part = part->next) {
        if (text.length > 0) text_add_string(&text, ".");
        text_add(&text, part->as.name.start, part->as.name.length);
    }
    return text;
}

/* The number of the module that was found under a name, or NO_MODULE. */
static int find_module(const Session* session, const char* name) {
    for (int i = 0; i < session->name_count; i++) {
        if (strcmp(session->names[i].name, name) == 0) return session->names[i].module;
    }
    return NO_MODULE;
}

static int find_module_with_file(const Session* session, const FileId* id) {
    for (int i = 0; i < session->module_count; i++) {
        if (same_file(&session->modules[i].id, id)) return i;
    }
    return NO_MODULE;
}

static void add_name(Session* session, const char* name, int module) {
    Heap* heap = session->globals.heap;
    if (session->name_count == session->name_capacity) {
        int old                = session->name_capacity;
        session->name_capacity = GROW_CAPACITY(old);
        session->names         = GROW_ARRAY(heap, ModuleName, session->names, old, session->name_capacity);
    }
    session->names[session->name_count++] = (ModuleName){.name = copy_text(heap, name), .module = module};
}

/* Adds a module that is still to be read, and returns its number. */
static int add_module(Session* session, const char* name, const char* path, const FileId* id, int used_by) {
    Heap* heap = session->globals.heap;
    if (session->module_count == session->module_capacity) {
        int old                  = session->module_capacity;
        session->module_capacity = GROW_CAPACITY(old);
        session->modules         = GROW_ARRAY(heap, Module, session->modules, old, session->module_capacity);
    }
    session->modules[session->module_count++] = (Module){
        .name = copy_text(heap, name), .path = copy_text(heap, path), .id = *id, .is_loading = true, .used_by = used_by};
    return globals_add_module(&session->globals);
}

/* Tells each `use` of a program which module it stands for. */
static void connect_uses(const Session* session, const Node* program) {
    Pool pool;
    pool_init(&pool, session->globals.heap);
    for (Node* node = program->as.parts.first; node != NULL; node = node->next) {
        if (node->type == NODE_USE) node->as.use.module = find_module(session, joined_path(&pool, node).chars);
    }
    pool_free(&pool);
}

/* ── Programs ── */

/*
 * Finds and prints all errors that show without the types, and sets the tree of the
 * program. All modules that it uses have been read before. Returns whether there are none.
 */
static bool parse_program(Session* session, Program* program) {
    Globals*    globals     = &session->globals;
    Heap*       heap        = globals->heap;
    KnownErrors known       = {0};
    ErrorList   errors;     /* all, in the order of the source */
    bool        has_modules = program->module == NO_MODULE && session->old_module_count > 0;
    while (true) {
        ErrorList found = {0};
        errors          = (ErrorList){0};
        program->tree   = program->in_library ? parse_library(&program->arena, program->source, &known.known, &errors)
                                              : parse(&program->arena, program->source, has_modules, &known.known, &errors);
        connect_uses(session, program->tree);
        globals->in_library = program->in_library;
        generate(globals, program->tree, program->path, errors.count == 0, &found);

        bool complete = update_known_errors(&known, &found);
        error_list_free(heap, &found);
        if (complete) break;
        error_list_free(heap, &errors);
        node_arena_free(&program->arena);
    }
    bool correct = errors.count == 0;
    error_list_report(&errors, program->source, program->path, session->reporter);
    error_list_free(heap, &errors);
    error_list_free(heap, &known.known);
    return correct;
}

static void free_program(Heap* heap, Program* program) {
    node_arena_free(&program->arena);
    free_text(heap, program->source);
}

static void add_program(Session* session, Program program) {
    if (session->count == session->capacity) {
        int old           = session->capacity;
        session->capacity = GROW_CAPACITY(old);
        session->programs = GROW_ARRAY(session->globals.heap, Program, session->programs, old, session->capacity);
    }
    session->programs[session->count++] = program;
}

/* How many files can use each other in a row, so that reading them doesn't overflow the C stack. */
#define FILES_IN_A_ROW_MAX 1000

static bool load_program(Session* session, Program program, int depth);

/* Tells how a file leads back to itself, as in "a.slv uses b.slv, which uses a.slv". */
static void add_circle(const Session* session, Text* text, int from, int to, const char* first) {
    if (from == to) {
        text_add_string(text, first);
        return;
    }
    add_circle(session, text, session->modules[from].used_by, to, first);
    text_add_string(text, text->length > (int)strlen(first) ? ", which uses " : " uses ");
    text_add_string(text, session->modules[from].path);
}

/*
 * Finds the module of a `use` in `program` and reads it, unless that was already done.
 * Prints an error if it isn't there, and all errors in it.
 */
static bool load_module(Session* session, const Program* program, const Node* use, int depth) {
    Heap* heap = session->globals.heap;
    Pool  pool;
    pool_init(&pool, heap);
    Text        problem = {.pool = &pool}, path = {.pool = &pool};
    const char* name    = joined_path(&pool, use).chars;
    int         module  = find_module(session, name);
    bool        is_main = false; /* whether it is the main file */
    bool        in_library = token_is(&use->as.use.path.first->as.name, "std");
    char*       source  = NULL;
    FileId      id;
    if (module != NO_MODULE) {
        /* It is there already. */
    } else if (in_library) {
        const char* library = use->as.use.path.count == 2 ? library_source(name + strlen("std.")) : NULL;
        if (library == NULL) {
            text_add_string(&problem, "There is no module ");
            text_add_string(&problem, name);
            text_add_string(&problem, ". Names starting with std belong to Solv, which has ");
            text_add_string(&problem, library_names());
        } else {
            source = copy_text(heap, library);
            text_add_string(&path, name);
            /* No file has it, so it is known by its name. */
            id = (FileId){.device = (dev_t)-1, .number = (ino_t)(uintptr_t)library};
        }
    } else if (depth == FILES_IN_A_ROW_MAX) {
        text_add_string(&problem, "Too many files use each other in a row");
    } else {
        source = read_module(heap, session->folder != NULL ? session->folder : "", name, &path, &id, &problem);
        const char* open = source != NULL && session->open_files != NULL
                               ? session->open_files->text_of(session->open_files->context, path.chars) : NULL;
        if (open != NULL) { /* what the editor shows counts, also before it is saved */
            free_text(heap, source);
            source = copy_text(heap, open);
        }
    }
    if (source != NULL) {
        is_main = session->has_main && same_file(&id, &session->main);
        module  = find_module_with_file(session, &id);
        if (module != NO_MODULE) add_name(session, name, module);
    }

    bool is_new = source != NULL && !is_main && module == NO_MODULE;
    if (is_main || (module != NO_MODULE && session->modules[module].is_loading)) {
        const char* first = is_main ? path.chars : session->modules[module].path;
        if (module == program->module) {
            text_add_string(&problem, first);
            text_add_string(&problem, " can't use itself");
        } else {
            text_add_string(&problem, "These files use each other in a circle: ");
            Text circle = {.pool = &pool};
            add_circle(session, &circle, program->module, module, first);
            text_add_string(&problem, circle.chars);
            text_add_string(&problem, ", which uses ");
            text_add_string(&problem, first);
        }
    }
    bool correct = problem.length == 0;
    if (!correct) {
        const NodeList* parts  = &use->as.use.path;
        TypeErrorList   errors = {0};
        const char*     start  = parts->first->start;
        type_error_list_add(heap, &errors, (TypeError){
            .start = start, .length = (int)(parts->last->start + parts->last->length - start), .message = problem.chars});
        type_error_list_print(&errors, program->source, program->path, session->reporter);
        type_error_list_free(heap, &errors);
    } else if (is_new) {
        module = add_module(session, name, path.chars, &id, program->module);
        add_name(session, name, module);
        const Module* added = &session->modules[module];
        correct = load_program(session, (Program){.source = source, .module = module, .name = added->name,
                                                  .path = added->path, .in_library = in_library},
                               depth + 1);
        session->modules[module].is_loading = false;
        source = NULL;
    }
    free_text(heap, source);
    pool_free(&pool);
    return correct;
}

/* Reads a program and adds it after all modules that it uses. Returns false after printing errors in any of them. */
static bool load_program(Session* session, Program program, int depth) {
    bool      correct = true;
    NodeArena arena;
    node_arena_init(&arena, session->globals.heap);
    const Node* uses = parse_uses(&arena, program.source);
    for (const Node* node = uses->as.parts.first; node != NULL; node = node->next)
        correct = load_module(session, &program, node, depth) && correct;
    node_arena_free(&arena);

    node_arena_init(&program.arena, session->globals.heap);
    correct = parse_program(session, &program) && correct;
    add_program(session, program);
    return correct;
}

/* ── Sessions ── */

static void mark_scripts(Heap* heap, void* owner) {
    const Session* session = owner;
    for (int i = 0; i < session->script_count; i++) heap_mark_object(heap, (Obj*)session->scripts[i]);
}

void session_init(Session* session, Heap* heap, bool is_repl) {
    *session = (Session){.is_repl = is_repl};
    globals_init(&session->globals, heap);
    session->roots = (RootSource){.mark = mark_scripts, .owner = session};
    heap_add_roots(heap, &session->roots);
}

void session_open(Session* session, const char* path) {
    session->folder   = folder_of(session->globals.heap, path);
    session->has_main = find_file(path, &session->main);
}

static void forget_types(Session* session) {
    if (session->checker != NULL) checker_free(session->checker);
    session->checker = NULL;
}

/* Takes back the last programs and modules, until there are only as many as given. */
static void drop_programs(Session* session, int count, int module_count, int name_count) {
    Heap* heap = session->globals.heap;
    while (session->count > count) free_program(heap, &session->programs[--session->count]);
    while (session->name_count > name_count) free_text(heap, session->names[--session->name_count].name);
    while (session->module_count > module_count) {
        const Module* module = &session->modules[--session->module_count];
        free_text(heap, module->name);
        free_text(heap, module->path);
    }
    globals_drop_modules(&session->globals, module_count);
}

void session_free(Session* session) {
    Heap* heap = session->globals.heap;
    forget_types(session);
    drop_programs(session, 0, 0, 0);
    FREE_ARRAY(heap, Program, session->programs, session->capacity);
    FREE_ARRAY(heap, Module, session->modules, session->module_capacity);
    FREE_ARRAY(heap, ModuleName, session->names, session->name_capacity);
    FREE_ARRAY(heap, ObjFunction*, session->scripts, session->script_capacity);
    free_text(heap, session->folder);
    heap_remove_roots(heap, &session->roots);
    globals_free(&session->globals);
}

/*
 * Checks the new programs after all before them. An error can leave anything behind in
 * the checker, so after one, the next program gets a new checker that goes through those
 * before it again.
 */
static bool check_programs(Session* session) {
    int first = session->old_count;
    if (session->checker == NULL) {
        session->checker = checker_new(session->globals.heap, session->is_repl);
        checker_watch(session->checker, session->reporter, session->index);
        for (int i = 0; i < first; i++) checker_add(session->checker, &session->programs[i]);
    }
    bool correct = true;
    for (int i = first; i < session->count; i++)
        correct = checker_add(session->checker, &session->programs[i]) && correct;
    if (session->index != NULL) index_checked(session->index, session->checker, session->programs, session->count);
    if (!correct) forget_types(session);
    return correct;
}

/* Generates the code of the new programs, after which nothing can go wrong. */
static void generate_scripts(Session* session) {
    int new_count = session->count - session->old_count;
    if (new_count > session->script_capacity) {
        session->scripts = GROW_ARRAY(session->globals.heap, ObjFunction*, session->scripts, session->script_capacity, new_count);
        session->script_capacity = new_count;
    }
    for (int i = session->old_count; i < session->count; i++) {
        const Program* program = &session->programs[i];
        ErrorList      errors  = {0}; /* there are none, or parse_program() would have found them */
        session->globals.in_library = program->in_library;
        session->scripts[session->script_count] = generate(&session->globals, program->tree, program->path, true, &errors);
        session->script_count++;
        if (program->module != NO_MODULE) globals_accept_module(&session->globals, program->module);
    }
}

static void drop_new_programs(Session* session) {
    drop_programs(session, session->old_count, session->old_module_count, session->old_name_count);
}

void session_undo(Session* session) {
    if (session->is_repl) drop_new_programs(session);
    forget_types(session);
    session->is_last_new = false;
}

ObjFunction* session_compile(Session* session, const char* source) {
    if (session->is_last_new) globals_accept(&session->globals);
    session->is_last_new      = false;
    session->old_count        = session->count;
    session->old_module_count = session->module_count;
    session->old_name_count   = session->name_count;
    session->script_count     = 0;

    Program program = {.source = copy_text(session->globals.heap, source), .module = NO_MODULE};
    bool    correct = load_program(session, program, 0) && check_programs(session);
    if (correct) generate_scripts(session);
    session->is_last_new = correct;
    if (!session->is_repl) forget_types(session);
    if (!session->is_repl || !correct) drop_new_programs(session);
    return correct ? session->scripts[session->script_count - 1] : NULL;
}
