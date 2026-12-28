#include "vm.h"
#include "compiler.h"
#include "library.h"
#include "lsp.h"
#include "repl.h"
#include "tasks.h"
#include "utils.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int run_file(VM* vm, const char* filename) {
    const char* source = read_text_file(filename);
    session_open(&vm->session, filename);
    Result      result = interpret(vm, source);
    free((void*)source);
    result = tasks_end(vm, result); /* the tasks that are left run to their end */
    if (result == RESULT_COMPILE_ERROR) return 65;
    if (result == RESULT_RUNTIME_ERROR) return 70;
    return 0;
}

static int check_file(const char* filename) {
    const char* source = read_text_file(filename);
    Heap        heap;
    heap_init(&heap);
    Session session;
    session_init(&session, &heap, false);
    session_open(&session, filename);
    bool correct = session_compile(&session, source) != NULL;
    session_free(&session);
    heap_free(&heap);
    free((void*)source);
    if (!correct) return 65;
    printf("%s: no type errors\n", filename);
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 2 && strcmp(argv[1], "lsp") == 0) return lsp_main(NULL);
    if (argc == 4 && strcmp(argv[1], "lsp") == 0 && strcmp(argv[2], "--log") == 0) return lsp_main(argv[3]);
    if (argc == 3 && strcmp(argv[1], "check") == 0) return check_file(argv[2]);
    if (argc > 2 && strcmp(argv[1], "check") == 0) {
        printf("Usage: solv [path [arguments]]\n       solv check path\n");
        return 64;
    }
    if (argc > 2) library_set_arguments(argc - 2, argv + 2); /* for std.system.args() */

    int exit_code = 0;
    VM  vm;
    vm_init(&vm, argc == 1);
    if (argc == 1) {
        repl(&vm);
    } else {
        exit_code = run_file(&vm, argv[1]);
    }
    vm_free(&vm);
    return exit_code;
}
