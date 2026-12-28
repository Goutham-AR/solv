#ifndef SOLV_ESCAPES_H
#define SOLV_ESCAPES_H

#include "common.h"
#include <stdio.h>

/* What a backslash can start in a string, for the message about any other. */
#define ESCAPES "\\n, \\t, \\r, \\\\, \\\" and \\u{1F600}"

/*
 * Reads the characters of a string from its text in the source, between the quotes,
 * one byte at a time. A backslash that starts no escape stands for itself, but the
 * parser reports it.
 */
typedef struct {
    const char* next;
    const char* end;
    char        bytes[4]; /* the character of the last escape */
    int         count;
    int         used;     /* how many of them were read */
} StringReader;

StringReader read_string(const char* start, int length);
bool         next_byte(StringReader* reader, char* byte); /* false at the end */

/*
 * The length of the first wrong escape in the text of a string, and where it is, or 0
 * if there is none. `is_character` tells whether it looks like \u{41}, but there is no
 * such character.
 */
int find_wrong_escape(const char* start, int length, const char** wrong, bool* is_character);

/* Prints a string the way it is written in the source, with its quotes. */
void print_with_escapes(FILE* out, const char* chars, int length);

#endif /* SOLV_ESCAPES_H */
