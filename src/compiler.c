#include "compiler.h"
#include "parser.h"

ObjFunction* compile(Heap* heap, const char* source) {
    Scanner scanner;
    scanner_init(&scanner, source);

    Parser parser;
    parser_init(&parser, &scanner, heap);

    Compiler compiler;
    parser_begin_function(&parser, &compiler, new_function(heap));

    parser_advance(&parser);
    while (!parser_match(&parser, TokenEof))
        parser_declaration(&parser);

    parser_emit_return(&parser);
    ObjFunction* script = parser_end_function(&parser);

    return parser_has_error(&parser) ? NULL : script;
}
