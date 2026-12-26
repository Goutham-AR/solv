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
    TokenAnd, TokenClass, TokenElse, TokenFalse,
    TokenFor, TokenIf, TokenIn, TokenMatch, TokenNeeds, TokenNil,
    TokenOr, TokenReturn,
    TokenParent, TokenThis, TokenTrue,
    TokenDef, TokenWhile,
    TokenEof,
    TokenError
} TokenType;

typedef struct {
    TokenType   type;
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

#endif /* SOLV_SCANNER_H */
