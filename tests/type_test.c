/*
 * Checks what a script can't see of types: the nodes that the parser makes of
 * them, which statements end with a ';', and what no program with correct types
 * shows: that its bytecode is the same without them, and which blocks have no value.
 */
#include "codegen.h"
#include "heap.h"
#include "parser.h"
#include "vm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEXT_MAX 4096

static int failed = 0;

static void check(const char* name, bool ok) {
    if (!ok) failed++;
    printf("%s %s\n", ok ? "ok  " : "FAIL", name);
}

/* ── The tree ── */

typedef struct {
    char text[TEXT_MAX];
    int  length;
} Output;

static void write_text(Output* out, const char* text, int length) {
    if (out->length + length >= TEXT_MAX) exit(2);
    memcpy(out->text + out->length, text, (size_t)length);
    out->length += length;
    out->text[out->length] = '\0';
}

static void write_string(Output* out, const char* text) { write_text(out, text, (int)strlen(text)); }

static const char* type_kind(const Node* node) {
    switch (node->type) {
    case NODE_NAME_TYPE:     return "name";
    case NODE_LIST_TYPE:     return "list";
    case NODE_MAP_TYPE:      return "map";
    case NODE_FUNCTION_TYPE: return "function";
    case NODE_OPTIONAL_TYPE: return "optional";
    default:                 return "WRONG";
    }
}

/* Writes the kind of a type, its place as `line:text`, and in brackets the types in it. */
static void write_type(Output* out, const Node* node) {
    if (node == NULL) {
        write_string(out, "none");
        return;
    }
    char line[32];
    snprintf(line, sizeof line, " %d:", node->line);
    write_string(out, type_kind(node));
    write_string(out, line);
    write_text(out, node->start, node->length);
    if (node->type == NODE_NAME_TYPE && node->as.parts.count == 0) return;

    write_string(out, " (");
    if (node->as.key != NULL) {
        write_type(out, node->as.key);
        write_string(out, ", ");
    }
    for (const Node* part = node->as.parts.first; part != NULL; part = part->next) {
        write_type(out, part);
        if (part->next != NULL) write_string(out, ", ");
    }
    if (node->type == NODE_FUNCTION_TYPE) write_string(out, " -> ");
    if (node->type != NODE_NAME_TYPE) write_type(out, node->as.value);
    write_string(out, ")");
}

static void write_names(Output* out, const NodeList* names) {
    write_string(out, "<");
    for (const Node* name = names->first; name != NULL; name = name->next) {
        write_text(out, name->as.name.start, name->as.name.length);
        if (name->next != NULL) write_string(out, ", ");
    }
    write_string(out, ">");
}

/* Writes the type of each of the `nodes`, which have names. */
static void write_types(Output* out, const NodeList* nodes) {
    for (const Node* node = nodes->first; node != NULL; node = node->next) {
        write_text(out, node->as.name.start, node->as.name.length);
        write_string(out, ": ");
        write_type(out, node->as.annotation);
        write_string(out, "; ");
    }
}

static void write_function(Output* out, const Node* node) {
    write_names(out, &node->as.function.type_parameters);
    write_string(out, " ");
    write_types(out, &node->as.function.parameters);
    write_string(out, "-> ");
    write_type(out, node->as.function.result);
}

/* Writes all types in one statement, but not those in the code of functions. */
static void write_statement(Output* out, const Node* node) {
    switch (node->type) {
    case NODE_DEF_VARIABLE:
        write_type(out, node->as.annotation);
        if (node->as.value != NULL && node->as.value->type == NODE_FUNCTION) {
            write_string(out, " = ");
            write_function(out, node->as.value);
        }
        break;
    case NODE_DEF_FUNCTION: write_function(out, node->as.value);           break;
    case NODE_DEF_METHOD:   write_function(out, node->as.method.function); break;
    case NODE_STRUCT:
        write_names(out, &node->as.type_parameters);
        write_string(out, " ");
        write_types(out, &node->as.parts);
        break;
    case NODE_ENUM:
        write_names(out, &node->as.type_parameters);
        write_string(out, " ");
        for (const Node* variant = node->as.parts.first; variant != NULL; variant = variant->next)
            write_types(out, &variant->as.parts);
        break;
    default: write_string(out, "WRONG");
    }
}

/* Checks the types in a program with a single statement. */
static void check_tree(const char* source, const char* expected) {
    Heap      heap;
    NodeArena arena;
    ErrorList known  = {0};
    ErrorList errors = {0};
    Output    out    = {.length = 0};
    heap_init(&heap);
    node_arena_init(&arena, &heap);

    const Node* program = parse(&arena, source, false, &known, &errors);
    if (program->as.parts.count == 1) write_statement(&out, program->as.parts.first);
    bool ok = errors.count == 0 && strcmp(out.text, expected) == 0;
    check(source, ok);
    if (!ok) printf("  expected %s\n  got      %s\n", expected, out.text);

    error_list_free(&heap, &errors);
    node_arena_free(&arena);
    heap_free(&heap);
}

static void check_trees(void) {
    /* Every kind of type */
    check_tree("def x = 1;", "none");
    check_tree("def x: number = 1;", "name 1:number");
    check_tree("def x: [ T ];", "list 1:[ T ] (name 1:T)");
    check_tree("def x: {K: V};", "map 1:{K: V} (name 1:K, name 1:V)");
    check_tree("def x: def();", "function 1:def() ( -> none)");
    check_tree("def x: def(A, B) -> R;",
               "function 1:def(A, B) -> R (name 1:A, name 1:B -> name 1:R)");
    check_tree("def x: Stack<number>= 1;", "name 1:Stack<number> (name 1:number)");
    check_tree("def x: Result<T, string>;", "name 1:Result<T, string> (name 1:T, name 1:string)");
    check_tree("def x: Stack<Stack<number>>= 1;",
               "name 1:Stack<Stack<number>> (name 1:Stack<number> (name 1:number))");
    check_tree("def x: T? = 1;", "optional 1:T? (name 1:T)");

    /* What '?' belongs to */
    check_tree("def x: def() -> number?;",
               "function 1:def() -> number? ( -> optional 1:number? (name 1:number))");
    check_tree("def x: (def() -> number)?;",
               "optional 1:(def() -> number)? (function 1:def() -> number ( -> name 1:number))");
    check_tree("def x: [T?]?;", "optional 1:[T?]? (list 1:[T?] (optional 1:T? (name 1:T)))");

    /* Every place */
    check_tree("def f<T, U>(a: T, b, c: [U]) -> U = 1;",
               "<T, U> a: name 1:T; b: none; c: list 1:[U] (name 1:U); -> name 1:U");
    check_tree("def f(a) {}", "<> a: none; -> none");
    check_tree("def f() -> {K: V} needs true {}", "<> -> map 1:{K: V} (name 1:K, name 1:V)");
    check_tree("def x: F = def(a: A) -> B = 1;", "name 1:F = <> a: name 1:A; -> name 1:B");
    check_tree("def S.f<T>(self, a: A) -> B {}", "<T> self: none; a: name 1:A; -> name 1:B");
    check_tree("struct S<T, U> { a: T, b, c = 1, d: U? = nil }",
               "<T, U> a: name 1:T; b: none; c: none; d: optional 1:U? (name 1:U); ");
    check_tree("enum E<T, U> { A(a: T, b), B, C(c: U) }", "<T, U> a: name 1:T; b: none; c: name 1:U; ");

    /* Lines are those that types start on */
    check_tree("def f(\n  a: [\n    A\n  ],\n  b: B\n)\n  ->\n  {K:\n V}? {}",
               "<> a: list 2:[\n    A\n  ] (name 3:A); b: name 5:B; "
               "-> optional 8:{K:\n V}? (map 8:{K:\n V} (name 8:K, name 9:V))");
}

/* ── The ';' after the last line of a block ── */

/* Checks whether the tree tells that the last statement in the block that `source` is has a ';'. */
static void check_semicolon(const char* source, bool expected) {
    Heap      heap;
    NodeArena arena;
    ErrorList known  = {0};
    ErrorList errors = {0};
    heap_init(&heap);
    node_arena_init(&arena, &heap);

    const Node* program = parse(&arena, source, false, &known, &errors);
    const Node* block   = program->as.parts.first->as.value;
    check(source, errors.count == 0 && block->type == NODE_BLOCK &&
                      block->as.parts.last->as.has_semicolon == expected);

    error_list_free(&heap, &errors);
    node_arena_free(&arena);
    heap_free(&heap);
}

static void check_semicolons(void) {
    check_semicolon("{ 5 }", false);
    check_semicolon("{ 5; }", true);
    check_semicolon("{ 5; 6 }", false);
    check_semicolon("{ if true { 1; } else { 2; } }", false);
    check_semicolon("{ if true { 1 } else { 2 }; }", true);
    check_semicolon("{ match 1 { _ => 1 } }", false);
    check_semicolon("{ match 1 { _ => 1 }; }", true);
    check_semicolon("{ { 1; } }", false);
    check_semicolon("{ { 1 }; }", true);
    check_semicolon("{ def() = 1 }", false);
    check_semicolon("{ def() { 1; }; }", true);
}

/* ── The bytecode ── */

static bool functions_equal(const ObjFunction* a, const ObjFunction* b);

static bool constants_equal(Value a, Value b) {
    if (a.type != b.type) return false;
    if (IS_NUMBER(a)) return AS_NUMBER(a) == AS_NUMBER(b);
    if (is_obj_type(a, OBJ_GLOBAL) && is_obj_type(b, OBJ_GLOBAL))
        return strcmp(AS_GLOBAL(a)->name->chars, AS_GLOBAL(b)->name->chars) == 0;
    if (IS_STRING(a) && IS_STRING(b)) return strcmp(AS_CSTRING(a), AS_CSTRING(b)) == 0;
    if (IS_FUNCTION(a) && IS_FUNCTION(b)) return functions_equal(AS_FUNCTION(a), AS_FUNCTION(b));
    return false;
}

static bool names_equal(const ObjString* a, const ObjString* b) {
    if (a == NULL || b == NULL) return a == b;
    return strcmp(a->chars, b->chars) == 0;
}

static bool functions_equal(const ObjFunction* a, const ObjFunction* b) {
    if (!names_equal(a->name, b->name) || a->arity != b->arity || a->has_self != b->has_self ||
        a->upvalue_count != b->upvalue_count || a->bytecode.count != b->bytecode.count ||
        a->bytecode.constants.count != b->bytecode.constants.count)
        return false;
    for (int i = 0; i < a->bytecode.count; i++) {
        if (a->bytecode.code[i] != b->bytecode.code[i]) return false;
        if (a->bytecode.lines[i] != b->bytecode.lines[i]) return false;
    }
    for (int i = 0; i < a->bytecode.constants.count; i++) {
        if (!constants_equal(a->bytecode.constants.values[i], b->bytecode.constants.values[i])) return false;
    }
    return true;
}

/* Compiles a program without checking its types. */
static ObjFunction* compile(Globals* globals, const char* source) {
    ErrorList known = {0}, errors = {0}, found = {0};
    NodeArena arena;
    node_arena_init(&arena, globals->heap);
    const Node*  program  = parse(&arena, source, false, &known, &errors);
    ObjFunction* function = generate(globals, program, NULL, true, &found);
    node_arena_free(&arena);
    if (errors.count + found.count > 0) exit(2);
    return function;
}

/*
 * Compiles a program with and without its types. Those are between '`' in
 * `source`, together with everything else that has to go with them.
 */
static void check_bytecode(const char* source) {
    char typed[TEXT_MAX];
    char untyped[TEXT_MAX];
    int  typed_length   = 0;
    int  untyped_length = 0;
    bool in_type        = false;
    if (strlen(source) >= TEXT_MAX) exit(2);
    for (const char* c = source; *c != '\0'; c++) {
        if (*c == '`') {
            in_type = !in_type;
            continue;
        }
        typed[typed_length++] = *c;
        if (!in_type) untyped[untyped_length++] = *c;
    }
    typed[typed_length]     = '\0';
    untyped[untyped_length] = '\0';

    /* A heap for each, because nothing marks the functions. */
    Heap typed_heap, untyped_heap;
    Globals typed_globals, untyped_globals;
    heap_init(&typed_heap);
    heap_init(&untyped_heap);
    globals_init(&typed_globals, &typed_heap);
    globals_init(&untyped_globals, &untyped_heap);
    const ObjFunction* a = compile(&typed_globals, typed);
    const ObjFunction* b = compile(&untyped_globals, untyped);
    check(typed, typed_length > untyped_length && a != NULL && b != NULL && functions_equal(a, b));
    globals_free(&typed_globals);
    globals_free(&untyped_globals);
    heap_free(&typed_heap);
    heap_free(&untyped_heap);
}

static void check_all_bytecode(void) {
    check_bytecode("def best`: Dog?` = nil;");
    check_bytecode("def later`: {string: [number]}`;");
    check_bytecode("def s`: Stack<number>`= 1;");
    check_bytecode("def add(a`: number`, b`: number`)` -> number` = a + b;");
    check_bytecode("def withdraw(balance`: number`, amount`: number`) -> `[`any`]`\n"
                   "  needs amount <= balance { balance - amount }");
    check_bytecode("def twice = def(x`: number`) -> `[`any`]` { x * 2 };");
    check_bytecode("struct Dog { name`: string`, age = 0, owner`: string?` = nil }");
    check_bytecode("enum Shape { Circle(radius`: number`), Rect(width`: number`, height`: number`), Empty }\n"
                   "def Shape.area(self)` -> number` = match self { Shape.Circle(r) => r, _ => 0 };");
    check_bytecode("struct Stack`<T>` { items`: [T]` = [] }\n"
                   "def Stack.push(self, value`: T`) { push(self.items, value); }\n"
                   "def Stack.map`<U>`(self, f`: def(T) -> U`) -> `[`any`]` { f(self) }");
    check_bytecode("enum Result`<T, E>` { Ok(value`: T`), Err(error`: E`) }");
    check_bytecode("def map`<T, U>`(list`: [T]`, f`: def(T) -> U`) -> `[`any`]` {\n"
                   "  def result`: [U]` = [];\n"
                   "  for item in list { push(result, f(item)); }\n"
                   "  result\n"
                   "}");
    check_bytecode("def f() -> `{string: `any`}` { ({\"a\": 1}) }");
    check_bytecode("for def i`: number` = 0; i < 3; i = i + 1 { def j`: number` = i; def() = j; }");
    check_bytecode("{ def a`: number` = 1; struct S`<T>` { x`: T` = a } def g(x`: any`) -> any { a + x } g }");
}

/* ── Blocks without a value ── */

static VM vm;

/* Runs a program without checking its types, and compares what it leaves in `r`. */
static void check_result(const char* source, Value expected) {
    vm_init(&vm, false);
    Result result = run_script(&vm, compile(&vm.session.globals, source));
    Value  r      = globals_find(&vm.session.globals, "r", 1)->value;
    check(source, result == RESULT_OK && values_equal(r, expected));
    vm_free(&vm);
}

static void check_results(void) {
    check_result("def f() -> number { 5 } def r = f();",             NUMBER_VAL(5));
    check_result("def f() -> number { 5; } def r = f();",            NIL_VAL);
    check_result("def f() { 5 } def r = f();",                       NIL_VAL);
    check_result("def f() { 5; } def r = f();",                      NIL_VAL);
    check_result("def f() = 5; def r = f();",                        NUMBER_VAL(5));
    check_result("def r = (def() { 5 })();",                         NIL_VAL);
    check_result("def r = (def() -> number { 5 })();",               NUMBER_VAL(5));
    check_result("struct S { } def S.f(self) { 5 } def r = S { }.f();", NIL_VAL);
    check_result("def r = if true { 5 } else { 6 };",                NUMBER_VAL(5));
    check_result("def r = if true { 5; } else { 6 };",               NIL_VAL);
    check_result("def r = if false { 5 } else { def x = 1; x; };",   NIL_VAL);
    check_result("def r = match 1 { _ => { 5 } };",                  NUMBER_VAL(5));
    check_result("def r = match 1 { x => { x; } };",                 NIL_VAL);
    check_result("def f() -> number { { 5 } } def r = f();",         NUMBER_VAL(5));
    check_result("def f() -> number { { 5; } } def r = f();",        NIL_VAL);
    check_result("def f() -> number { { 5 }; } def r = f();",        NIL_VAL);
    check_result("def f(a: number) -> number { a; def() = a; } def r = f(1);", NIL_VAL);
    check_result("def f() { } def r = f();",                         NIL_VAL);
    check_result("def f() { def i = 0; while i < 3 { i = i + 1; } } def r = f();",   NIL_VAL);
    check_result("def f() { for def i = 0; i < 3; i = i + 1 { i } } def r = f();",   NIL_VAL);
    check_result("def f() { def x = 1; } def r = f();",             NIL_VAL);
    check_result("def f() { def g() = 1; } def r = f();",           NIL_VAL);
    check_result("def f(a: bool) { if a { 1 } else { 2 }; } def r = f(true);", NIL_VAL);
}

int main(void) {
    check_trees();
    check_semicolons();
    check_all_bytecode();
    check_results();
    return failed == 0 ? 0 : 1;
}
