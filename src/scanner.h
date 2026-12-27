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
    TokenSemiColon, TokenSlash, TokenStar,
    TokenPipe,
    /* one, two or three character tokens */
    TokenNot, TokenNotEqual,
    TokenEqual, TokenEqualEqual,
    TokenLess, TokenLessEqual,
    TokenGreater, TokenGreaterEqual,
    TokenFatArrow,
    TokenDotDot, TokenDotDotEqual,
    /* literals */
    TokenIdentifier, TokenString, TokenNumber,
    /* keywords */
    TokenAnd, TokenElse, TokenEnum, TokenFalse,
    TokenFor, TokenIf, TokenIn, TokenMatch, TokenNeeds, TokenNil,
    TokenOr, TokenReturn,
    TokenStruct, TokenTrue,
    TokenDef, TokenWhile,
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

bool identifiers_equal(const Token* a, const Token* b); /* whether they have the same text */

#endif /* SOLV_SCANNER_H */
