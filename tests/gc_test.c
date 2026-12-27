/*
 * Checks what a script can't see: that the heap stays small while a program
 * keeps making garbage. Whether the right objects survive is checked by the
 * golden tests, above all when they run on the build with DEBUG_STRESS_GC.
 */
#include "vm.h"
#include <stdio.h>

/* Far fewer than any of the programs below makes, far more than any of them keeps. */
#define OBJECTS_MAX 30000
#define STRING_CAPACITY_MAX 65536

static VM  vm;
static int failed = 0;

static int count_objects(void) {
    int count = 0;
    for (const Obj* object = vm.heap.objects; object != NULL; object = object->next) count++;
    return count;
}

static void check(const char* name, bool ok, int actual) {
    if (!ok) failed++;
    printf("%s %s (%d)\n", ok ? "ok  " : "FAIL", name, actual);
}

/* Runs `source` a number of times, as separate lines in the REPL would. */
static void check_garbage(const char* name, const char* source, int times, Result expected) {
    vm_init(&vm, true);
    Result result = expected;
    for (int i = 0; i < times && result == expected; i++) result = interpret(&vm, source);
    int count = count_objects();
    check(name, result == expected && count < OBJECTS_MAX, count);
    vm_free(&vm);
}

/* Makes the 5^8 strings of eight digits from 0 to 4. */
#define LOOP(name) "for def " name " = 0; " name " < 5; " name " = " name " + 1 {"
#define STRINGS_LOOP                                                                           \
    "def digit(n: number) -> string = match n { 0 => \"0\", 1 => \"1\", 2 => \"2\", 3 => \"3\", _ => \"4\" };"    \
    LOOP("a") LOOP("b") LOOP("c") LOOP("d") LOOP("e") LOOP("f") LOOP("g") LOOP("h")            \
    "digit(h) + digit(g) + digit(f) + digit(e) + digit(d) + digit(c) + digit(b) + digit(a);"   \
    "} } } } } } } }"

/* Freed strings leave gaps in the table, which must not make it grow with every new string. */
static void check_string_table(void) {
    vm_init(&vm, true);
    Result result   = interpret(&vm, STRINGS_LOOP);
    int    capacity = vm.heap.strings.capacity;
    check("table of strings", result == RESULT_OK && capacity <= STRING_CAPACITY_MAX, capacity);
    vm_free(&vm);
}

int main(void) {
    check_garbage("strings", STRINGS_LOOP, 1, RESULT_OK);
    check_string_table();

    check_garbage("closures and their variables",
        "for def i = 0; i < 100000; i = i + 1 { def x = i; def get() -> number = x; get(); }", 1, RESULT_OK);

    /* Each closure is held by the variable it captures, so counting references would keep it. */
    check_garbage("cycles",
        "for def i = 0; i < 100000; i = i + 1 { def f(n: number) -> number = if n > 0 { f(n - 1) } else { n }; f(1); }",
        1, RESULT_OK);

    check_garbage("lists and maps",
        "for def i = 0; i < 100000; i = i + 1 { def l: [any] = [i, {i: [i]}]; push(l, l); for x in l { x } }",
        1, RESULT_OK);

    check_garbage("structs and their values",
        "for def i = 0; i < 50000; i = i + 1 { struct S { me: S? = nil, i = i } def S.get(self) -> number = self.i;"
        "  def s = S {}; s.me = s; s.get(); }", 1, RESULT_OK);
    check_garbage("enums and their values",
        "for def i = 0; i < 50000; i = i + 1 { enum E { No, Has(v: [E]) } def E.get(self) -> [E] = match self {"
        "  E.Has(v) => v, E.No => [] }; def l: [E] = []; def e = E.Has(l); push(l, e); e.get(); E.No.get(); }",
        1, RESULT_OK);
    check_garbage("comparisons",
        "def a = [[1], [2]]; def b = [[1], [2]]; for def i = 0; i < 100000; i = i + 1 { a == b; }",
        1, RESULT_OK);

    /* Marking this one by recursion would overflow the C stack. */
    check_garbage("a list 300000 deep, then dropped",
        "def deep: any = 0; for def i = 0; i < 300000; i = i + 1 { deep = [deep]; } deep = nil;"
        "for def i = 0; i < 600000; i = i + 1 { [i]; }", 1, RESULT_OK);

    /* So would comparing these. The script fails if they aren't equal. */
    check_garbage("comparing lists 100000 deep",
        "def deep() -> any { def l: any = 0; for def i = 0; i < 100000; i = i + 1 { l = [l]; } l }"
        "{ def a = deep(); def b = deep(); if a != b or a == [b] { [0][1]; } } for def i = 0; i < 600000; i = i + 1 { [i]; }",
        1, RESULT_OK);

    /* The same for variants that hold each other. */
    check_garbage("comparing variants 100000 deep",
        "enum E { No, Has(e: E) } def deep() -> E { def e = E.No; for def i = 0; i < 100000; i = i + 1 { e = E.Has(e); } e }"
        "{ def a = deep(); def b = deep(); if a != b or a == E.Has(b) { [0][1]; } } for def i = 0; i < 600000; i = i + 1 { [i]; }",
        1, RESULT_OK);

    check_garbage("finished scripts",
        "def f(a: number) -> def() -> number { def g() -> number = a; g } f(1)();", 10000, RESULT_OK);
    check_garbage("scripts that didn't compile",
        "{ def f(a: number) -> def() -> number { def g() -> number = a; g } ) }", 40000, RESULT_COMPILE_ERROR);
    check_garbage("scripts with type errors",
        "{ def f(a: number) -> def() -> number { def g() -> number = a; g } f(nil); }", 12000, RESULT_COMPILE_ERROR);
    check_garbage("scripts that failed",
        "{ def x = 1; def f() -> number = x; [0][f()]; }", 10000, RESULT_RUNTIME_ERROR);

    return failed == 0 ? 0 : 1;
}
