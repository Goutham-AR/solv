#include "escapes.h"
#include <string.h>

#define MAX_DIGITS 6 /* of the number in \u{...} */

typedef enum {
    ESCAPE,
    NO_ESCAPE,
    NO_CHARACTER, /* \u{...} with a number that no character has */
} EscapeKind;

typedef struct {
    EscapeKind  kind;
    const char* end;   /* after the escape, or after the part of it that could be read */
    u32         value; /* the number of the character */
} Escape;

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* An escape such as \u{1F600}, from its '{'. */
static Escape read_number_escape(const char* at, const char* end) {
    Escape escape = {.kind = NO_ESCAPE, .end = at};
    if (at == end || *at != '{') return escape;
    const char* digits = ++at;
    for (; at < end && hex_digit(*at) >= 0; at++) {
        if (at - digits < MAX_DIGITS) escape.value = escape.value * 16 + (u32)hex_digit(*at);
    }
    escape.end = at;
    if (at == end || *at != '}') return escape;
    escape.end = at + 1;
    if (at == digits || at - digits > MAX_DIGITS) return escape;
    bool is_surrogate = escape.value >= 0xD800 && escape.value <= 0xDFFF; /* half of a character in UTF-16 */
    escape.kind       = escape.value > 0x10FFFF || is_surrogate ? NO_CHARACTER : ESCAPE;
    return escape;
}

/* The escape that starts with the backslash at `at`. */
static Escape read_escape(const char* at, const char* end) {
    Escape escape = {.kind = ESCAPE, .end = at + 1};
    if (escape.end == end) return (Escape){.kind = NO_ESCAPE, .end = end};
    char c = *escape.end++;
    switch (c) {
    case 'n':  escape.value = '\n'; return escape;
    case 't':  escape.value = '\t'; return escape;
    case 'r':  escape.value = '\r'; return escape;
    case '\\': escape.value = '\\'; return escape;
    case '"':  escape.value = '"';  return escape;
    case 'u':  return read_number_escape(escape.end, end);
    default:   break;
    }
    escape.kind = NO_ESCAPE;
    if ((u8)c < ' ') escape.end--; /* only the backslash can be shown in a message */
    while (escape.end < end && ((u8)*escape.end & 0xC0) == 0x80) escape.end++; /* the rest of a character */
    return escape;
}

/* Writes a character in UTF-8. Returns how many bytes it takes. */
static int encode(u32 value, char bytes[4]) {
    if (value < 0x80) {
        bytes[0] = (char)value;
        return 1;
    }
    int count = value < 0x800 ? 2 : value < 0x10000 ? 3 : 4;
    for (int i = count - 1; i > 0; i--) {
        bytes[i] = (char)(0x80 | (value & 0x3F));
        value >>= 6;
    }
    bytes[0] = (char)((0xF00 >> count & 0xFF) | value);
    return count;
}

StringReader read_string(const char* start, int length) {
    return (StringReader){.next = start, .end = start + length};
}

bool next_byte(StringReader* reader, char* byte) {
    if (reader->used < reader->count) {
        *byte = reader->bytes[reader->used++];
        return true;
    }
    if (reader->next == reader->end) return false;
    if (*reader->next == '\\') {
        Escape escape = read_escape(reader->next, reader->end);
        if (escape.kind == ESCAPE) {
            reader->next  = escape.end;
            reader->count = encode(escape.value, reader->bytes);
            reader->used  = 1;
            *byte         = reader->bytes[0];
            return true;
        }
    }
    *byte = *reader->next++;
    return true;
}

int find_wrong_escape(const char* start, int length, const char** wrong, bool* is_character) {
    const char* end = start + length;
    while ((start = memchr(start, '\\', (size_t)(end - start))) != NULL) {
        Escape escape = read_escape(start, end);
        if (escape.kind != ESCAPE) {
            *wrong        = start;
            *is_character = escape.kind == NO_CHARACTER;
            return (int)(escape.end - start);
        }
        start = escape.end;
    }
    return 0;
}

void print_with_escapes(FILE* out, const char* chars, int length) {
    fputc('"', out);
    for (int i = 0; i < length; i++) {
        char c = chars[i];
        switch (c) {
        case '\n': fputs("\\n", out);  break;
        case '\t': fputs("\\t", out);  break;
        case '\r': fputs("\\r", out);  break;
        case '\\': fputs("\\\\", out); break;
        case '"':  fputs("\\\"", out); break;
        default:
            if ((u8)c < ' ' || c == 0x7F) fprintf(out, "\\u{%X}", (unsigned)c);
            else                          fputc(c, out);
        }
    }
    fputc('"', out);
}
