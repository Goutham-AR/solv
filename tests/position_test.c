/*
 * Checks that fields and methods are found by their position, and not by their name,
 * wherever the types tell which struct or enum it is. Programs print the same either
 * way, so the other tests don't notice when this only got slower.
 */
#include "debug.h"
#include "vm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failed = 0;

static void print_code(ObjFunction* function) {
    debug_disassemble_function(function);
    const ValueArray* constants = &function->bytecode.constants;
    for (int i = 0; i < constants->count; i++) {
        if (IS_FUNCTION(constants->values[i])) print_code(AS_FUNCTION(constants->values[i]));
    }
}

/* The instructions of the last one of these programs, which are lines of the REPL. */
static const char* code_of(const char* const* lines, int count) {
    static VM   vm;
    static char code[1 << 16];
    FILE*       file = tmpfile();
    if (file == NULL) exit(2);
    fflush(stdout);
    int saved = dup(STDOUT_FILENO);

    vm_init(&vm, true);
    for (int i = 0; i < count - 1; i++) {
        if (interpret(&vm, lines[i]) != RESULT_OK) exit(2);
    }
    ObjFunction* script = session_compile(&vm.session, lines[count - 1]);
    if (script == NULL) exit(2);
    fflush(stdout);
    dup2(fileno(file), STDOUT_FILENO);
    print_code(script);
    fflush(stdout);
    dup2(saved, STDOUT_FILENO);
    close(saved);
    vm_free(&vm);

    rewind(file);
    code[fread(code, 1, sizeof code - 1, file)] = '\0';
    fclose(file);
    return code;
}

static void check_code(const char* name, const char* code, const char* const* wanted, const char* const* unwanted) {
    bool ok = true;
    for (; *wanted != NULL; wanted++) {
        if (strstr(code, *wanted) != NULL) continue;
        printf("     no%s\n", *wanted);
        ok = false;
    }
    for (; *unwanted != NULL; unwanted++) {
        if (strstr(code, *unwanted) == NULL) continue;
        printf("     there is%s\n", *unwanted);
        ok = false;
    }
    printf("%s %s\n", ok ? "ok  " : "FAIL", name);
    if (!ok) failed++;
}

/* If a method isn't in its place, the VM looks for its name. That works, but is slow. */
static void check_methods(const char* source, const char* name, int count) {
    static VM vm;
    vm_init(&vm, true);
    bool ok = interpret(&vm, source) == RESULT_OK;
    const Value       type    = globals_find(&vm.session.globals, name, (int)strlen(name))->value;
    const ValueArray* methods = IS_ENUM(type) ? &AS_ENUM(type)->methods : &AS_STRUCT(type)->methods;
    if (methods->count != count) ok = false;
    for (int i = 0; i < methods->count; i++) ok = ok && IS_CLOSURE(methods->values[i]);
    vm_free(&vm);
    printf("%s the methods of %s\n", ok ? "ok  " : "FAIL", name);
    if (!ok) failed++;
}

/* Instructions only get longer for the 257th constant, and one that is used twice counts once. */
static void check_wide(int count, bool is_wide) {
    static char source[8192];
    size_t      length = 0;
    for (int i = 0; i < 2 * (count - 1); i++)
        length += (size_t)snprintf(source + length, sizeof source - length, "%s%d", i == 0 ? "def l = [" : ", ", i % (count - 1));
    snprintf(source + length, sizeof source - length, "];");
    const char* line = source;
    const char* code = code_of(&line, 1);
    bool        ok   = (strstr(code, " Wide ") != NULL) == is_wide;
    printf("%s %d constants\n", ok ? "ok  " : "FAIL", count);
    if (!ok) failed++;
}

#define LINES(...)  (const char*[]){__VA_ARGS__}, (int)(sizeof((const char*[]){__VA_ARGS__}) / sizeof(char*))
#define WORDS(...)  (const char*[]){__VA_ARGS__, NULL}
#define BY_NAME     " GetField ", " SetField ", " InitField ", " Invoke ", " Method "

#define DOG "struct Dog { name: string, age: number, owner: string? = nil }\n"

int main(void) {
    check_code("fields", code_of(LINES(DOG "def f(d: Dog) { d.age = d.age + 1; print(d.name); }")),
               WORDS(" GetFieldAt 1\n", " SetFieldAt 1\n", " GetFieldAt 0\n"), WORDS(BY_NAME));
    check_code("fields of what a call or a list gives",
               code_of(LINES(DOG "def f(l: [Dog]) -> Dog { l[0].age = 2; l[1] } def g(l: [Dog]) = f(l).age;")),
               WORDS(" GetFieldAt 1\n", " SetFieldAt 1\n"), WORDS(BY_NAME));
    check_code("fields of a value that could be nil or anything",
               code_of(LINES(DOG "def f(d: Dog?, x: any) { if d != nil { print(d.age); } match x { y: Dog => print(y.name), _ => {} } }")),
               WORDS(" GetFieldAt 1\n", " GetFieldAt 0\n"), WORDS(BY_NAME));
    check_code("fields of a struct with type parameters",
               code_of(LINES("struct Pair<A, B> { a: A, b: B } def f<T>(p: Pair<T, [T]>) -> T { p.a = p.b[0]; p.a }")),
               WORDS(" GetFieldAt 0\n", " GetFieldAt 1\n", " SetFieldAt 0\n"), WORDS(BY_NAME));

    check_code("creating with all fields", code_of(LINES(DOG "def d = Dog { owner: nil, age: 1, name: \"Rex\" };")),
               WORDS(" InitFieldAt 0\n", " InitFieldAt 1\n", " InitFieldAt 2\n", " Slide 1\n"), WORDS(BY_NAME, " NewDone"));
    check_code("creating with a default", code_of(LINES(DOG "def d = Dog { age: 1, name: \"Rex\" };")),
               WORDS(" InitFieldAt 0\n", " InitFieldAt 1\n", " NewDone", " Default 2 "), WORDS(BY_NAME));

    check_code("methods",
               code_of(LINES(DOG "def Dog.a(self) = self.age; def Dog.b(self) { self.a(); self.a(); } def f(d: Dog) { d.b(); }")),
               WORDS(" InvokeAt ", "operand 1\n", " MethodAt "), WORDS(BY_NAME));
    check_code("functions of a struct",
               code_of(LINES(DOG "def Dog.make(name: string) = Dog { name: name, age: 0 }; print(Dog.make(\"Rex\").name);")),
               WORDS(" InvokeAt ", " MethodAt "), WORDS(BY_NAME));
    check_code("methods and functions of an enum",
               code_of(LINES("enum E { A } def E.make() = E.A; def E.m(self) = self == E.A; print(E.make().m());")),
               WORDS(" InvokeAt ", " MethodAt "), WORDS(" Invoke ", " Method "));
    check_code("fields that hold a function", code_of(LINES("struct F { n: number, f: def(number) -> number } def g(x: F) = x.f(x.n);")),
               WORDS(" CallFieldAt 1 operand 1\n", " GetFieldAt 0\n"), WORDS(BY_NAME));
    check_code("inside a function",
               code_of(LINES("def f() -> number { struct P { x: number, y = 2 } def P.m(self) = self.y; def p = P { x: 1 }; p.x + p.m() }")),
               WORDS(" InitFieldAt 0\n", " GetFieldAt 0\n", " GetFieldAt 1\n", " InvokeAt ", " MethodAt "), WORDS(BY_NAME));

    check_code("in a later line of the REPL", code_of(LINES(DOG "def Dog.a(self) = 1;", "def d = Dog { age: 1, name: \"Rex\" };",
                                                            "def Dog.b(self) = self.a() + d.age; print(d.b()); d.age = 2;")),
               WORDS(" GetFieldAt 1\n", " SetFieldAt 1\n", " InvokeAt ", " MethodAt "), WORDS(BY_NAME));
    check_code("a struct defined again, and a value of the old one",
               code_of(LINES("struct S { a: number, b: number }", "def old = S { a: 1, b: 2 };",
                             "struct S { b: number, a: number }", "print(old.b); print(S { a: 1, b: 2 }.b);")),
               WORDS(" GetFieldAt 1\n", " GetFieldAt 0\n"), WORDS(BY_NAME));

    check_code("no wide operands in a short program", code_of(LINES(DOG "def f(d: Dog) = d.age; print(f(Dog { name: \"a\", age: 1 }));")),
               WORDS(" Constant "), WORDS(" Wide ", "Far "));
    check_wide(256, false);
    check_wide(257, true);
    check_methods("struct S { a: number } def S.m(self) = 1; def S.make() = S { a: 1 }; def S.n(self) = 2;", "S", 3);
    check_methods("enum E { A } def E.m(self) = 1; def E.make() = E.A;", "E", 2);
#ifndef NDEBUG
    check_code("a check in front of each position",
               code_of(LINES("struct F { f: def() } def g(x: F) { x.f(); x.f = x.f; } g(F { f: def() { } });")),
               WORDS(" CheckField ", "operand 0\n"), WORDS(BY_NAME));
#endif
    printf("%d failed\n", failed);
    return failed > 0;
}
