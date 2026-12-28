#ifndef SOLV_PARSER_H
#define SOLV_PARSER_H

#include "common.h"
#include "ast.h"
#include "errors.h"

/*
 * Reads only the `use` lines at the start of a program, so that the modules can be found
 * before the rest is read. The result is a BLOCK with a USE for each line without an
 * error, and parse() reports the errors in the others.
 */
Node* parse_uses(NodeArena* arena, const char* source);

/*
 * Reads a whole program into a tree, whose root is a BLOCK. The nodes belong to
 * `arena`, and point into `source`. After an error, the parser skips the rest of
 * the statement and goes on, so there is a tree in any case.
 *
 * `known` are the errors that generate() found in the tree of an earlier parse()
 * of the same source. The parser treats them like its own, and sets `hides_another`
 * for those that kept it from reporting one of its own in the same statement. All
 * errors, in the order of the source, are added to `errors`.
 *
 * `has_modules` tells that an earlier line in the REPL has a `use`. Only with one, there
 * or in the program itself, are names like `module.Struct` allowed in all their places,
 * and otherwise the errors are those of a language without modules.
 */
Node* parse(NodeArena* arena, const char* source, bool has_modules, ErrorList* known, ErrorList* errors);

/*
 * The same for a module of the standard library. There, a named function can end with ';'
 * in place of a body, as in `pub def sqrt(x: number) -> number;`, and is written in C.
 */
Node* parse_library(NodeArena* arena, const char* source, ErrorList* known, ErrorList* errors);

#endif /* SOLV_PARSER_H */
