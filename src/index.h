#ifndef SOLV_INDEX_H
#define SOLV_INDEX_H

#include "common.h"
#include "checker.h"

/*
 * A question of the language server about a program, which the type checker answers
 * while it goes through it: what a name stands for, or what could be written at a
 * place. The checker tells it about every name it looks up, see note() in check_parts.h,
 * so the answers can never disagree with `solv check`. Only `solv lsp` makes one, and
 * puts it into Session.index.
 */

typedef enum { ASK_HOVER, ASK_DEFINITION, ASK_COMPLETION } Question;

/* The kinds of completion items, as the protocol numbers them. */
typedef enum {
    ITEM_METHOD         = 2,
    ITEM_FUNCTION       = 3,
    ITEM_FIELD          = 5,
    ITEM_VARIABLE       = 6,
    ITEM_MODULE         = 9,
    ITEM_ENUM           = 13,
    ITEM_KEYWORD        = 14,
    ITEM_CASE           = 20,
    ITEM_STRUCT         = 22,
    ITEM_TYPE_PARAMETER = 25,
} ItemKind;

typedef struct {
    char*    label;
    char*    detail; /* its type, or NULL */
    ItemKind kind;
} Item;

/* A place in a text as the protocol counts it: lines and characters from 0. */
typedef struct {
    int line;
    int character;
} Position;

/* What is known about a name at the cursor, see index.c. */
typedef enum { NO_PLACE, PLACE_NAME, PLACE_TYPE, PLACE_MEMBER, PLACE_TYPE_MEMBER, PLACE_PATTERN_MEMBER } PlaceKind;

typedef struct Index {
    /* The question, which the language server sets */
    Question    question;
    const char* path;     /* the program that it is about, as Program.path: NULL for the main file */
    int         offset;   /* the place, in bytes from the start of that program */
    bool        in_bytes; /* positions count bytes, and not UTF-16 units */

    /* The answer */
    bool     checked;     /* the types were checked, so the answer is complete */
    char*    hover;       /* Markdown, or NULL */
    bool     has_target;  /* where the name is defined: */
    char*    target_path; /* as Program.path, NULL for the main file */
    bool     target_in_library;
    Position target_start;
    Position target_end;
    PlaceKind place;      /* for a completion: what the checker found at the place */
    Item*    items;
    int      item_count;
    int      item_capacity;

    /* What the checker has told it so far, see index.c */
    bool                 recording; /* the program that is checked now is the one asked about */
    const char*          source;    /* then its text */
    struct Note*         notes;
    int                  note_count;
    int                  note_capacity;
    struct Snapshot*     snapshot;  /* of the names at the place, for a completion */
} Index;

void index_init(Index* index, Question question, const char* path, int offset, bool in_bytes);
void index_free(Index* index);

/*
 * The checker calls this when it starts with a program, whose module has the path `path`,
 * or NULL for the main file. The session calls index_checked() when all are checked.
 */
void index_start(Index* index, const char* source, const char* path);
void index_checked(Index* index, Checker* checker, const Program* programs, int count);

/* Converts a place in bytes into one as the protocol counts it, and back. */
Position index_position(const char* text, int offset, bool in_bytes);
int      index_offset(const char* text, Position position, bool in_bytes);

#endif /* SOLV_INDEX_H */
