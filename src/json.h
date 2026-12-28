#ifndef SOLV_JSON_H
#define SOLV_JSON_H

#include "common.h"

/*
 * JSON for the language server, which talks to editors in it. This has nothing to do
 * with Solv's values: it only reads the messages and writes the answers.
 */

typedef enum { JSON_NULL, JSON_FALSE, JSON_TRUE, JSON_NUMBER, JSON_STRING, JSON_ARRAY, JSON_OBJECT } JsonType;

typedef struct Json Json;

typedef struct {
    const char* key;
    size_t      key_length;
    Json*       value;
} JsonMember;

struct Json {
    JsonType type;
    double   number;
    const char* text;   /* NUMBER: as it was written, to give it back the same, in the text that was read */
    size_t      text_length;
    char*       string; /* STRING: in UTF-8, ending with a '\0', which it can also have inside */
    size_t      length;
    Json*       items;  /* ARRAY */
    JsonMember* members; /* OBJECT */
    int         count;
};

/* Owns all values that json_parse() makes. */
typedef struct {
    struct JsonBlock* blocks;
} JsonArena;

void json_arena_free(JsonArena* arena);

/*
 * Reads a whole text, which must be one JSON value with nothing but spaces around it.
 * Returns NULL if it isn't. A string that isn't valid UTF-8 or has a lone surrogate gets
 * U+FFFD in those places.
 */
Json* json_parse(JsonArena* arena, const char* text, size_t length);

/* The member of an object, or NULL if it hasn't one or isn't an object. */
const Json* json_get(const Json* object, const char* key);
/* The text of a string, or NULL for anything else. */
const char* json_string(const Json* value);
/* Whether it is a whole number that fits an int, which it then gives. */
bool json_int(const Json* value, int* number);

/* Text that grows, in which JSON is written. Commas come by themselves. */
typedef struct {
    char*  chars;
    size_t length;
    size_t capacity;
    u32    has_items; /* a bit for each object or array that is open: whether a comma must come first */
    int    depth;
    bool   after_key;
} JsonWriter;

void json_writer_free(JsonWriter* writer);
/* Takes the text, which ends with a '\0'. The writer is empty afterwards. */
char* json_take(JsonWriter* writer);

void json_begin_object(JsonWriter* writer);
void json_end_object(JsonWriter* writer);
void json_begin_array(JsonWriter* writer);
void json_end_array(JsonWriter* writer);
void json_key(JsonWriter* writer, const char* key); /* the next value belongs to it */
void json_add_string(JsonWriter* writer, const char* chars, size_t length);
void json_add_text(JsonWriter* writer, const char* text); /* a string that ends with a '\0' */
void json_add_int(JsonWriter* writer, long long number);
void json_add_bool(JsonWriter* writer, bool value);
void json_add_null(JsonWriter* writer);
void json_add_raw(JsonWriter* writer, const char* json); /* JSON that is already written */
void json_add_value(JsonWriter* writer, const Json* value);

#endif /* SOLV_JSON_H */
