/*
 * Calls the functions of std.files that are written in C with a result that already
 * holds a value, as the C stack can have there from before. Each has to give nil when
 * nothing went wrong, and not the value that was there. Which value was left there
 * depends on the compiler, so the golden tests could miss this: once it was a pointer
 * into the text of a module that had been freed.
 *
 * It also gives the functions of std.tasks values of the wrong kind, which the checker
 * keeps from them, and each one has to refuse them with an error and not wait.
 */
#include "library.h"
#include "vm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static VM  vm;
static int failed = 0;

static Value keep_string(const char* text) {
    Value value = OBJ_VAL(copy_string(&vm.heap, text, (int)strlen(text)));
    vm_keep(&vm, value);
    return value;
}

static Value keep_list(void) {
    Value value = OBJ_VAL(new_list(&vm.heap));
    vm_keep(&vm, value);
    return value;
}

/* Calls std.files' `name` with `args`, where the result starts as a string that isn't nil. */
static void check(const char* name, const Value* args) {
    NativeFn function = library_function("std.files", name);
    Value    result   = keep_string("left over");
    bool     ok       = function != NULL && function(&vm, args, &result);
    if (ok && IS_NIL(result)) {
        printf("ok   %s\n", name);
        return;
    }
    failed++;
    printf("FAIL %s gave ", name);
    if (ok) obj_print(stdout, result);
    printf("%s\n", ok ? " and not nil" : "an error");
}

/* Calls std.tasks' `name` with `args`, which it has to refuse. */
static void refuse(const char* name, const Value* args) {
    NativeFn function = library_function("std.tasks", name);
    Value    result   = NIL_VAL;
    bool     ok       = function != NULL && function(&vm, args, &result);
    if (function != NULL && !ok && !vm.switching && vm.tasks == NULL) {
        printf("ok   %s refuses it\n", name);
        return;
    }
    failed++;
    printf("FAIL %s %s\n", name, function == NULL ? "isn't there" : ok ? "took it" : "began to wait");
    vm.switching = false;
}

int main(void) {
    char folder[] = "/tmp/solv_native_test_XXXXXX";
    if (mkdtemp(folder) == NULL) return 2;
    char path[sizeof folder + 16];
    snprintf(path, sizeof path, "%s/a.txt", folder);

    vm_init(&vm, false);
    Value at_folder = keep_string(folder), at_file = keep_string(path), text = keep_string("text");
    check("write_file", (Value[]){at_file, text, BOOL_VAL(false)});
    check("write_file", (Value[]){at_file, text, BOOL_VAL(true)});
    check("read_file", (Value[]){at_file, keep_list()});
    check("list_folder", (Value[]){at_folder, keep_list()});
    check("delete_file", (Value[]){at_file});

    Value number = NUMBER_VAL(1);
    refuse("spawn", (Value[]){number});
    refuse("finished", (Value[]){number});
    refuse("value", (Value[]){text});
    refuse("channel", (Value[]){text});
    refuse("channel", (Value[]){NUMBER_VAL(-1)});
    refuse("channel", (Value[]){NUMBER_VAL(0.5)});
    refuse("send", (Value[]){number, number});
    refuse("take", (Value[]){text});
    refuse("taken", (Value[]){text});
    refuse("close", (Value[]){keep_list()});
    vm_free(&vm);

    unlink(path);
    rmdir(folder);
    printf("%d failed\n", failed);
    return failed > 0;
}
