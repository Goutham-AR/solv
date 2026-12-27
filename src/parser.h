#ifndef SOLV_PARSER_H
#define SOLV_PARSER_H

#include "common.h"
#include "ast.h"
#include "errors.h"

/*
 * Reads a whole program into a tree, whose root is a BLOCK. The nodes belong to
 * `arena`, and point into `source`. After an error, the parser skips the rest of
 * the statement and goes on, so there is a tree in any case.
 *
 * `known` are the errors that generate() found in the tree of an earlier parse()
 * of the same source. The parser treats them like its own, and sets `hides_another`
 * for those that kept it from reporting one of its own in the same statement. All
 * errors, in the order of the source, are added to `errors`.
 */
Node* parse(NodeArena* arena, const char* source, ErrorList* known, ErrorList* errors);

#endif /* SOLV_PARSER_H */
