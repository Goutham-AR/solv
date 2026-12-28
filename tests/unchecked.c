/*
 * A REPL without the type checker, for the tests in tests/unchecked. The virtual
 * machine still checks the types of all values that it uses, and as no program
 * that the checker accepts can show that, this runs programs that it wouldn't.
 */
#include "codegen.h"
#include "parser.h"
#include "vm.h"
#include "tasks.h"
#include <stdio.h>

static void run(VM* vm, const char* line) {
    Globals*  globals = &vm->session.globals;
    ErrorList known = {0}, errors = {0}, found = {0};
    NodeArena arena;
    node_arena_init(&arena, &vm->heap);
    const Node*  program = parse(&arena, line, false, &known, &errors);
    ObjFunction* script  = generate(globals, program, NULL, errors.count == 0, &found);
    node_arena_free(&arena);

    bool compiled = errors.count + found.count == 0;
    error_list_print(&errors, NULL);
    error_list_print(&found, NULL);
    error_list_free(&vm->heap, &errors);
    error_list_free(&vm->heap, &found);
    if (!compiled) return;
    globals_accept(globals);
    run_script(vm, script);
}

int main(void) {
    static char line[4096];
    VM          vm;
    vm_init(&vm, true);
    while (true) {
        printf(">>> ");
        if (!fgets(line, sizeof line, stdin)) break;
        run(&vm, line);
    }
    printf("\n");
    tasks_end(&vm, RESULT_OK);
    vm_free(&vm);
    return 0;
}
