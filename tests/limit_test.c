/*
 * Runs programs that are too long to keep as files: with thousands of variables,
 * constants and captured variables, and with jumps over a lot of code. Each checks
 * its own results, and stops with an error if one is wrong.
 */
#include "codegen.h"
#include "parser.h"
#include "vm.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failed = 0;

/* ── Sources ── */

typedef struct {
    char*  text;
    size_t length;
    size_t capacity;
} Source;

static void add(Source* source, const char* format, ...) {
    char    part[1024];
    va_list args;
    va_start(args, format);
    int length = vsnprintf(part, sizeof part, format, args);
    va_end(args);
    if (length < 0 || (size_t)length >= sizeof part) exit(2);
    if (source->length + (size_t)length + 1 > source->capacity) {
        source->capacity = 2 * source->capacity + sizeof part;
        source->text     = realloc(source->text, source->capacity);
        if (source->text == NULL) exit(2);
    }
    memcpy(source->text + source->length, part, (size_t)length + 1);
    source->length += (size_t)length;
}

/* Adds `format`, which gets the number twice, for each number from `first` to before `end`. */
static void add_each(Source* source, const char* format, int first, int end) {
    for (int i = first; i < end; i++) {
        add(source, format, i, i);
        if (i % 10 == 9) add(source, "\n");
    }
}

/* Adds code that stops the program unless a condition is true. */
#define EXPECT(condition) "if !(" condition ") { [1][7]; }\n"

/* ── Running them ── */

static char errors[4096]; /* what the last program wrote to stderr */

static Result run(const char* source, bool checked) {
    static VM vm;
    FILE*     file = tmpfile();
    if (file == NULL) exit(2);
    fflush(stderr);
    int saved = dup(STDERR_FILENO);
    dup2(fileno(file), STDERR_FILENO);

    vm_init(&vm, false);
    Result result = RESULT_COMPILE_ERROR;
    if (checked) {
        result = interpret(&vm, source);
    } else {
        Globals*  globals = &vm.session.globals;
        ErrorList known = {0}, parsing = {0}, found = {0};
        NodeArena arena;
        node_arena_init(&arena, &vm.heap);
        const Node*  program = parse(&arena, source, false, &known, &parsing);
        ObjFunction* script  = generate(globals, program, NULL, parsing.count == 0, &found);
        node_arena_free(&arena);
        error_list_print(&parsing, NULL);
        error_list_print(&found, NULL);
        bool compiled = parsing.count + found.count == 0;
        error_list_free(&vm.heap, &parsing);
        error_list_free(&vm.heap, &found);
        globals_accept(globals);
        if (compiled) result = run_script(&vm, script);
    }
    vm_free(&vm);

    fflush(stderr);
    dup2(saved, STDERR_FILENO);
    close(saved);
    rewind(file);
    errors[fread(errors, 1, sizeof errors - 1, file)] = '\0';
    fclose(file);
    return result;
}

static void check(const char* name, bool ok) {
    if (!ok) failed++;
    printf("%s %s\n", ok ? "ok  " : "FAIL", name);
    if (!ok) printf("     %.*s\n", (int)strcspn(errors, "\n"), errors);
}

static void check_runs(const char* name, Source* source) {
    check(name, run(source->text, true) == RESULT_OK && errors[0] == '\0');
}

/* The program must not compile, with exactly this error. */
static void check_error(const char* name, Source* source, const char* error) {
    check(name, run(source->text, true) == RESULT_COMPILE_ERROR && strcmp(errors, error) == 0);
}

static void finish(Source* source) {
    free(source->text);
    *source = (Source){0};
}

/* ── Top-level variables ── */

static void check_globals(int count) {
    char   name[64];
    Source source = {0};
    add_each(&source, "def v%d = %d; ", 0, count);
    add(&source, "def sum() -> number { def s = 0;\n");
    add_each(&source, "s = s + v%d; ", 0, count);
    add(&source, "s }\n");
    add(&source, EXPECT("sum() == %d"), count / 2 * (count - 1));
    add_each(&source, "v%d = v%d + 1; ", 0, count);
    add(&source, EXPECT("sum() == %d"), count / 2 * (count - 1) + count);
    add(&source, EXPECT("v0 == 1 and v255 == 256 and v256 == 257 and v%d == %d"), count - 1, count);
    snprintf(name, sizeof name, "%d top-level variables", count);
    check_runs(name, &source);
    finish(&source);
}

/* ── Constants ── */

#define CONSTANTS_ERROR                                                                      \
    "A function or the top level can't use more than 65536 different numbers, strings, functions and names\n"

static void check_constants(void) {
    Source source = {0};
    add(&source, "def f() -> number { def s = 0;\n");
    add_each(&source, "s = s + %d; ", 0, 1000);
    add_each(&source, "if \"%d\" != \"%d\" { s = 0; } ", 0, 1000);
    add(&source, "s }\n" EXPECT("f() == 499500"));
    check_runs("a function with 2000 constants", &source);
    finish(&source);

    add(&source, "def n = 0;\n");
    for (int i = 0; i < 66000; i++) add(&source, i % 10 == 9 ? "n = n + 1;\n" : "n = n + 1; ");
    add(&source, EXPECT("n == 66000"));
    check_runs("a constant that is used 66000 times", &source);
    finish(&source);

    /* The numbers and l, which is the last one. */
    for (int over = 0; over <= 1; over++) {
        add(&source, "{ def l: [number] = [\n");
        add_each(&source, "%d, ", 0, 65536 + over);
        add(&source, "];\n");
        add(&source, "}\n");
        if (over) check_error("65537 constants", &source, "[line 6555] Error at '65536': " CONSTANTS_ERROR);
        else      check_runs("65536 constants", &source);
        finish(&source);
    }
}

/*
 * Everything that has a constant as an operand, in a function that has `count` others
 * before. With 253 to 256, the one or other is the last that fits into a byte.
 */
static void check_features(int count, bool checked) {
    char   name[64];
    Source source = {0};
    add(&source, "def g = 1;\ndef f() -> number { def many = 0;\n");
    add_each(&source, "many = %d; ", 1000, 1000 + count);
    add(&source, "g = g + 1;\n" EXPECT("g == 2"));
    add(&source, "def positive(n: number) -> number needs n > 0 = n;\n" EXPECT("positive(3) == 3"));
    add(&source, "struct Dog { name: string, age: number = 7, bark: def(number) -> number }\n"
                 "def Dog.older(self, by: number) -> number { self.age = self.age + by; self.age }\n"
                 "def Dog.make(name: string) -> Dog = Dog { name: name, bark: def(n: number) = n * 2 };\n"
                 "def dog = Dog.make(\"Rex\");\n"
                 EXPECT("dog.name == \"Rex\" and dog.age == 7 and dog.older(3) == 10 and dog.bark(4) == 8")
                 "dog.age = 20;\n" EXPECT("dog.age == 20 and dog == Dog { name: \"Rex\", age: 20, bark: dog.bark }"));
    add(&source, "enum Shape { None, Rect(width: number, height: number) }\n"
                 "def Shape.area(self) -> number = match self { Shape.None => 0, Shape.Rect(w, h) => w * h };\n"
                 "def Shape.square(n: number) -> Shape = Shape.Rect(n, n);\n"
                 EXPECT("Shape.square(4).area() == 16 and Shape.None.area() == 0"));
    add(&source, "def x: any = dog;\n"
                 EXPECT("match x { 5000 => false, \"five\" => false, 6000..7000 => false, d: Dog => true, _ => false }"));
    add(&source, "many }\n" EXPECT("f() == %d"), 999 + count);
    snprintf(name, sizeof name, "all kinds of constants after %d others%s", count, checked ? "" : ", without types");
    check(name, run(source.text, checked) == RESULT_OK && errors[0] == '\0');
    finish(&source);
}

/* ── Local and captured variables ── */

static void check_locals(int count) {
    char   name[64];
    Source source = {0};
    add(&source, "def f() -> number {\n");
    add_each(&source, "def v%d = %d; ", 0, count);
    add(&source, "def s = 0;\n");
    add_each(&source, "v%d = v%d + 1; ", 0, count);
    add_each(&source, "s = s + v%d; ", 0, count);
    add(&source, "s }\n" EXPECT("f() == %d"), count / 2 * (count + 1));
    snprintf(name, sizeof name, "%d local variables", count);
    check_runs(name, &source);
    finish(&source);
}

static void check_too_many_locals(void) {
    Source source = {0};
    add(&source, "def f() {\n");
    add_each(&source, "def v%d = %d; ", 0, 16384);
    add(&source, "}\n");
    check_error("16384 local variables", &source, "[line 1640] Error at 'v16383': Too many local variables in function\n");
    finish(&source);
}

/* Two functions around it have the 16385 variables, because one can't have so many. */
static void check_too_many_captured(void) {
    Source source = {0};
    add(&source, "def f() {\n");
    add_each(&source, "def a%d = 1; ", 0, 10000);
    add(&source, "def g() {\n");
    add_each(&source, "def b%d = 1; ", 0, 6385);
    add(&source, "\ndef h() { def s = 0;\n");
    add_each(&source, "s = s + a%d; ", 0, 10000);
    add_each(&source, "s = s + b%d; ", 0, 6385);
    add(&source, "} } }\n");
    /* Without types, because only the code generator has this limit. */
    check("16385 captured variables",
          run(source.text, false) == RESULT_COMPILE_ERROR &&
              strcmp(errors, "[line 3281] Error at 'b6384': Too many captured variables in function\n") == 0);
    finish(&source);
}

static void check_captured(void) {
    Source source = {0};
    /* The innermost function finds them in the one around it, which has captured them, too. */
    add(&source, "def f() -> number {\n");
    add_each(&source, "def v%d = %d; ", 0, 1000);
    add(&source, "def middle() -> number { def inner() -> number { def s = 0;\n");
    add_each(&source, "v%d = v%d + 1; ", 0, 1000);
    add_each(&source, "s = s + v%d; ", 0, 1000);
    add(&source, "s }\ninner() }\ndef first = middle();\n" EXPECT("v0 == 1 and v256 == 257 and v999 == 1000") "first }\n");
    add(&source, EXPECT("f() == 500500"));
    check_runs("1000 captured variables", &source);
    finish(&source);

    /* Each pass of a loop has its own, also far up in the function's part of the stack. */
    add(&source, "def f() -> number {\n");
    add_each(&source, "def v%d = %d; ", 0, 700);
    add(&source, "def all: [def() -> number] = [];\n"
                 "for (def i = 0; i < 3; i = i + 1) { push(all, def() = i); }\n"
                 "for i in [10, 20] { def j = i + v699; push(all, def() = j); }\n"
                 "all[0]() + all[1]() + all[2]() + all[3]() + all[4]() }\n" EXPECT("f() == 1431"));
    check_runs("captured variables of a loop after 700 others", &source);
    finish(&source);

    /* The end of a block far up must not take captured variables below it off the stack. */
    add(&source, "def f() -> number {\n");
    add_each(&source, "def v%d = %d; ", 0, 700);
    add(&source, "def get() -> number = v250 + v255 + v256;\n"
                 "{ def inner = 1; def get_inner() -> number = inner; get_inner(); }\n"
                 "v250 = 1000; v255 = 2000; v256 = 3000; get() }\n" EXPECT("f() == 6000"));
    check_runs("captured variables that change after a block far above them", &source);
    finish(&source);

    /* `break` and `continue` drop them all, and only those of the pass. */
    add(&source, "def f() -> number { def all: [def() -> number] = []; def before = 5;\nfor i in [1, 2, 3] {\n");
    add_each(&source, "def v%d = %d; ", 0, 700);
    add(&source, "push(all, def() = v600 + i); if i == 1 { continue; } if i == 2 { break; } }\n"
                 "def after = 6; before + after + all[0]() + all[1]() }\n" EXPECT("f() == 1214"));
    check_runs("a break and a continue with 700 variables", &source);
    finish(&source);

    /* A block that gives a value drops them all at once. */
    add(&source, "def f() -> number { def before = 5; def block = if true {\n");
    add_each(&source, "def v%d = %d; ", 0, 700);
    add(&source, "def get() -> number = v600; get() + v699 } else { 0 };\ndef after = 6; before + block + after }\n"
                 EXPECT("f() == 1310"));
    check_runs("a block with 700 variables that gives a value", &source);
    finish(&source);

    /* The second Many is more than 255 places above the pair. */
    add(&source, "enum Many { Of(");
    add_each(&source, "a%d: number, ", 0, 254);
    add(&source, "last: number) }\nenum Pair { Of(a: Many, b: Many) }\n");
    add(&source, "def m = Many.Of(");
    add_each(&source, "%d, ", 0, 254);
    add(&source, "254);\nif !(match Pair.Of(m, m) { Pair.Of(Many.Of(");
    add_each(&source, "a%d, ", 0, 254);
    add(&source, "x), Many.Of(");
    add_each(&source, "b%d, ", 0, 254);
    add(&source, "y)) => x + y + a1 + b253 == 762 }) { [1][7]; }\n");
    check_runs("a pattern with 510 names", &source);
    finish(&source);
}

/* ── Jumps ── */

/* More than 65535 bytes of code that add 10000 to n. */
static void add_long_code(Source* source) {
    for (int i = 0; i < 1000; i++) add(source, "n = n + 1; n = n + 1; n = n + 1; n = n + 1; n = n + 1; "
                                               "n = n + 1; n = n + 1; n = n + 1; n = n + 1; n = n + 1;\n");
}

/* `before` and `after` are around the long code in f, `expected` is checked after it. */
static void check_jump(const char* name, const char* before, const char* after, const char* expected) {
    Source source = {0};
    add(&source, "def f(yes: bool) -> number { def n = 0;\n%s\n", before);
    add_long_code(&source);
    add(&source, "%s\nn }\nif !(%s) { [1][7]; }\n", after, expected);
    check_runs(name, &source);
    finish(&source);
}

static void check_long_default(void) {
    Source source = {0};
    add(&source, "struct S { a: [number] = [\n");
    add_each(&source, "%d, ", 0, 30000);
    add(&source, "] }\n");
    check_error("a default that is too long", &source, "[line 3002] Error at ']': The default of a field is too long\n");
    finish(&source);
}

/* Adds an expression whose code has `size` bytes, which can't be 3 or 5, and returns its value. */
static int add_expression(Source* source, int size) {
    int value = 1;
    add(source, "1"); /* 2 bytes */
    for (size -= 2; size % 3 != 0; size -= 4, value--) add(source, " + -1");
    for (int i = 0; i < size / 3; i++, value++) add(source, i % 20 == 19 ? " + 1\n" : " + 1");
    return value;
}

/* A jump has two bytes for a distance of up to 65535. This tries all distances around that. */
static void check_longest_jumps(void) {
    bool all_run = true, right_error = true;
    int  defaults = 0, too_long = 0;
    for (int size = 65500; size <= 65550; size++) {
        Source source = {0};
        add(&source, "def f(yes: bool) -> number { def n = 0; if yes { n = ");
        int value = add_expression(&source, size);
        add(&source, "; } n }\n" EXPECT("f(true) == %d and f(false) == 0"), value);
        if (run(source.text, true) != RESULT_OK) all_run = false;
        finish(&source);

        add(&source, "struct S { a: number = ");
        value = add_expression(&source, size);
        add(&source, " }\n" EXPECT("S { }.a == %d and S { a: -5 }.a == -5"), value);
        if (run(source.text, true) == RESULT_OK) defaults++;
        else if (strstr(errors, "The default of a field is too long\n") != NULL) too_long++;
        else right_error = false;
        finish(&source);
    }
    check("jumps over 65535 bytes, and some more or less", all_run);
    check("defaults of 65535 bytes, and some more or less", right_error && defaults > 0 && too_long > 0);
}

/* With any argument, it leaves out what takes too long if each new object starts a garbage collection. */
int main(int argc, char** argv) {
    (void)argv;
    check_globals(1000);
    if (argc > 1) {
        for (int count = 252; count <= 256; count++) check_features(count, true);
        check_locals(300);
        check_captured();
        printf("%d failed\n", failed);
        return failed > 0;
    }
    check_globals(10000);
    check_constants();
    for (int count = 200; count <= 260; count++) {
        check_features(count, true);
        check_features(count, false);
    }
    check_features(1000, true);
    check_features(1000, false);
    check_locals(300);
    check_locals(2000);
    check_too_many_locals();
    check_captured();
    check_too_many_captured();

    check_jump("a long if",       "if yes {", "}", "f(true) == 10000 and f(false) == 0");
    check_jump("a long else",     "if yes { n = 5; } else {", "}", "f(true) == 5 and f(false) == 10000");
    check_jump("a long while",    "while yes and n < 25000 {", "}", "f(true) == 30000 and f(false) == 0");
    check_jump("a long for",      "for (def i = 0; i < 3; i = i + 1) {", "}", "f(true) == 30000");
    check_jump("a long for in",   "for i in [1, 2] {", "}", "f(true) == 20000");
    check_jump("a long way to the end from a break in a while", "while yes { if n > 0 { break; }", "}", "f(true) == 10000 and f(false) == 0");
    check_jump("a long way to the end from a break in a for",
               "for (def i = 0; ; i = i + 1) { if i == 2 { break; }", "}", "f(true) == 20000");
    check_jump("a long way to the end from a break in a for in", "for i in [1, 2, 3] { if i == 3 { break; }", "}", "f(true) == 20000");
    check_jump("a long way back from a continue in a while",
               "while n < 25000 {", "if yes { continue; } n = n + 90000; }", "f(true) == 30000 and f(false) == 100000");
    check_jump("a long way to the step from a continue",
               "for (def i = 0; i < 3; i = i + 1) { if i == 1 { continue; }", "}", "f(true) == 20000");
    check_jump("a long way back from a continue in a for in",
               "for i in [1, 2] {", "if i == 1 { continue; } n = n + 1; }", "f(true) == 20001");
    check_jump("a long arm",      "match yes { true => {", "}, false => { n = 7; } }", "f(true) == 10000 and f(false) == 7");
    check_jump("a long last arm", "match yes { true => { n = 7; }, false => {", "} }", "f(true) == 7 and f(false) == 10000");
    check_jump("a long and",      "def b = yes and match 1 { _ => {", "n > 0 } }; if b { n = n + 1; }", "f(true) == 10001 and f(false) == 0");
    check_jump("a long or",       "def b = yes or match 1 { _ => {", "n < 0 } }; if b { n = n + 1; }", "f(true) == 1 and f(false) == 10000");
    check_long_default();
    check_longest_jumps();

    printf("%d failed\n", failed);
    return failed > 0;
}
