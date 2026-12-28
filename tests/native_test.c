/*
 * Calls the functions of std.files that are written in C with a result that already
 * holds a value, as the C stack can have there from before. Each has to give nil when
 * nothing went wrong, and not the value that was there. Which value was left there
 * depends on the compiler, so the golden tests could miss this: once it was a pointer
 * into the text of a module that had been freed.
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
    vm_free(&vm);

    unlink(path);
    rmdir(folder);
    printf("%d failed\n", failed);
    return failed > 0;
}
