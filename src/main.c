#include "vm.h"
#include "repl.h"
#include "utils.h"
#include <stdio.h>
#include <stdlib.h>

static int run_file(VM* vm, const char* filename) {
    const char* source = read_text_file(filename);
    Result      result = interpret(vm, source);
    free((void*)source);
    if (result == RESULT_COMPILE_ERROR) return 65;
    if (result == RESULT_RUNTIME_ERROR) return 70;
    return 0;
}

int main(int argc, char** argv) {
    if (argc > 2) {
        printf("Usage: solv [path]");
        return 64;
    }

    int exit_code = 0;
    VM  vm;
    vm_init(&vm);
    if (argc == 1) {
        repl(&vm);
    } else {
        exit_code = run_file(&vm, argv[1]);
    }
    vm_free(&vm);
    return exit_code;
}
