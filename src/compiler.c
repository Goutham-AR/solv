#include "compiler.h"
#include "parser.h"

/* The functions being compiled, which hold all constants found so far. */
static void mark_parser_roots(Heap* heap, void* owner) {
    const Parser* parser = owner;
    for (const Compiler* c = parser->compiler; c != NULL; c = c->enclosing)
        heap_mark_object(heap, (Obj*)c->function);
}

ObjFunction* compile(Heap* heap, const char* source) {
    Scanner scanner;
    scanner_init(&scanner, source);

    Parser parser;
    parser_init(&parser, &scanner, heap);
    RootSource roots = {.mark = mark_parser_roots, .owner = &parser};
    heap_add_roots(heap, &roots);

    Compiler compiler;
    parser_begin_function(&parser, &compiler, new_function(heap));

    parser_advance(&parser);
    while (!parser_match(&parser, TokenEof))
        parser_declaration(&parser);

    parser_emit_return(&parser);
    ObjFunction* script = parser_end_function(&parser);
    heap_remove_roots(heap, &roots);

    return parser_has_error(&parser) ? NULL : script;
}
