#ifndef SOLV_SCANNER_H
#define SOLV_SCANNER_H

#include "common.h"

typedef enum {
    /* single character tokens */
    TokenLeftParen, TokenRightParen,
    TokenLeftBrace, TokenRightBrace,
    TokenLeftBracket, TokenRightBracket,
    TokenComma, TokenDot, TokenColon,
    TokenMinus, TokenPlus,
    TokenSemiColon, TokenSlash, TokenStar, TokenPercent,
    TokenPipe, TokenQuestion,
    /* one, two or three character tokens */
    TokenNot, TokenNotEqual,
    TokenEqual, TokenEqualEqual,
    TokenLess, TokenLessEqual,
    TokenGreater, TokenGreaterEqual,
    TokenFatArrow,
    TokenDotDot, TokenDotDotEqual,
    TokenArrow, /* only made by scanner_join_arrow() */
    /* literals */
    TokenIdentifier, TokenString, TokenNumber,
    /* keywords */
    TokenAnd, TokenAs, TokenBreak, TokenContinue, TokenElse, TokenEnum, TokenFalse,
    TokenFor, TokenIf, TokenIn, TokenMatch, TokenNeeds, TokenNil,
    TokenOr, TokenPub, TokenReturn,
    TokenStruct, TokenTrue,
    TokenDef, TokenUse, TokenWhile,
    TokenEof,
    TokenError
} TokenType;

typedef struct {
    TokenType   type;
    bool        after_error; /* set by the parser if it was skipping the rest of a statement */
    const char* start;   /* pointer into source (not NUL-terminated) */
    int         length;
    int         line;
} Token;

typedef struct {
    const char* start;
    const char* current;
    int         line;
} Scanner;

void  scanner_init(Scanner* scanner, const char* source);
Token scanner_scan_token(Scanner* scanner);

/*
 * Two tokens are different next to a type. These read the last one again: a '-'
 * as '->', if a '>' follows it, and '>=' as '>', which leaves the '=' for the next.
 */
Token scanner_join_arrow(Scanner* scanner, Token minus);
Token scanner_split_greater_equal(Scanner* scanner);

bool identifiers_equal(const Token* a, const Token* b); /* whether they have the same text */
/* An ordinary name, except that a function with it as first parameter is called on a value. */
bool is_self(const Token* name);

#endif /* SOLV_SCANNER_H */
