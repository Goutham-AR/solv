#include "json.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>

/* ── Reading ── */

typedef struct JsonBlock {
    struct JsonBlock* next;
    size_t            used;
    size_t            size;
    max_align_t       data[];
} JsonBlock;

static void* arena_take(JsonArena* arena, size_t size) {
    size = (size + sizeof(max_align_t) - 1) / sizeof(max_align_t) * sizeof(max_align_t);
    JsonBlock* block = arena->blocks;
    if (block == NULL || block->size - block->used < size) {
        size_t capacity = size > 16384 ? size : 16384;
        block           = malloc(sizeof(JsonBlock) + capacity);
        if (block == NULL) abort();
        block->next   = arena->blocks;
        block->used   = 0;
        block->size   = capacity;
        arena->blocks = block;
    }
    void* memory = (char*)block->data + block->used;
    block->used += size;
    return memory;
}

void json_arena_free(JsonArena* arena) {
    JsonBlock* block = arena->blocks;
    while (block != NULL) {
        JsonBlock* next = block->next;
        free(block);
        block = next;
    }
    arena->blocks = NULL;
}

typedef struct {
    JsonArena*  arena;
    const char* c;
    const char* end;
    int         depth;
} Reader;

enum { MOST_DEPTH = 200 };

static void skip_space(Reader* r) {
    while (r->c < r->end && (*r->c == ' ' || *r->c == '\t' || *r->c == '\n' || *r->c == '\r')) r->c++;
}

static bool take(Reader* r, const char* word) {
    size_t length = strlen(word);
    if ((size_t)(r->end - r->c) < length || memcmp(r->c, word, length) != 0) return false;
    r->c += length;
    return true;
}

/* Text that grows, for strings and for the items of arrays and objects. */
typedef struct {
    char*  chars;
    size_t length;
    size_t capacity;
} Bytes;

static void bytes_add(Bytes* bytes, const void* data, size_t length) {
    if (bytes->length + length + 1 > bytes->capacity) {
        size_t capacity = bytes->capacity < 64 ? 64 : bytes->capacity;
        while (bytes->length + length + 1 > capacity) capacity *= 2;
        bytes->chars    = realloc(bytes->chars, capacity);
        if (bytes->chars == NULL) abort();
        bytes->capacity = capacity;
    }
    memcpy(bytes->chars + bytes->length, data, length);
    bytes->length += length;
}

static void add_code_point(Bytes* bytes, u32 point) {
    char   out[4];
    size_t length;
    if (point < 0x80) {
        out[0] = (char)point, length = 1;
    } else if (point < 0x800) {
        out[0] = (char)(0xC0 | point >> 6), out[1] = (char)(0x80 | (point & 0x3F)), length = 2;
    } else if (point < 0x10000) {
        out[0] = (char)(0xE0 | point >> 12), out[1] = (char)(0x80 | (point >> 6 & 0x3F));
        out[2] = (char)(0x80 | (point & 0x3F)), length = 3;
    } else {
        out[0] = (char)(0xF0 | point >> 18), out[1] = (char)(0x80 | (point >> 12 & 0x3F));
        out[2] = (char)(0x80 | (point >> 6 & 0x3F)), out[3] = (char)(0x80 | (point & 0x3F)), length = 4;
    }
    bytes_add(bytes, out, length);
}

/* The size of a valid UTF-8 character at `c`, or 0. */
static size_t utf8_size(const unsigned char* c, const unsigned char* end) {
    if (c[0] < 0x80) return 1;
    size_t size;
    u32    point;
    if (c[0] >= 0xC2 && c[0] <= 0xDF)      size = 2, point = c[0] & 0x1F;
    else if (c[0] >= 0xE0 && c[0] <= 0xEF) size = 3, point = c[0] & 0x0F;
    else if (c[0] >= 0xF0 && c[0] <= 0xF4) size = 4, point = c[0] & 0x07;
    else return 0;
    if ((size_t)(end - c) < size) return 0;
    for (size_t i = 1; i < size; i++) {
        if ((c[i] & 0xC0) != 0x80) return 0;
        point = point << 6 | (c[i] & 0x3F);
    }
    if ((size == 3 && (point < 0x800 || (point >= 0xD800 && point <= 0xDFFF))) || (size == 4 && (point < 0x10000 || point > 0x10FFFF)))
        return 0;
    return size;
}

static int hex_digits(Reader* r) {
    if (r->end - r->c < 4) return -1;
    int value = 0;
    for (int i = 0; i < 4; i++) {
        char c = r->c[i];
        int  digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (digit < 0) return -1;
        value = value * 16 + digit;
    }
    r->c += 4;
    return value;
}

static bool read_string(Reader* r, char** string, size_t* length) {
    if (r->c >= r->end || *r->c != '"') return false;
    r->c++;
    Bytes bytes = {0};
    while (true) {
        if (r->c >= r->end) goto fail;
        unsigned char c = (unsigned char)*r->c;
        if (c == '"') break;
        if (c < 0x20) goto fail;
        if (c != '\\') {
            size_t size = utf8_size((const unsigned char*)r->c, (const unsigned char*)r->end);
            if (size == 0) {
                add_code_point(&bytes, 0xFFFD);
                r->c++;
            } else {
                bytes_add(&bytes, r->c, size);
                r->c += size;
            }
            continue;
        }
        r->c++;
        if (r->c >= r->end) goto fail;
        char escape = *r->c++;
        switch (escape) {
        case '"':  bytes_add(&bytes, "\"", 1); break;
        case '\\': bytes_add(&bytes, "\\", 1); break;
        case '/':  bytes_add(&bytes, "/", 1); break;
        case 'b':  bytes_add(&bytes, "\b", 1); break;
        case 'f':  bytes_add(&bytes, "\f", 1); break;
        case 'n':  bytes_add(&bytes, "\n", 1); break;
        case 'r':  bytes_add(&bytes, "\r", 1); break;
        case 't':  bytes_add(&bytes, "\t", 1); break;
        case 'u': {
            int unit = hex_digits(r);
            if (unit < 0) goto fail;
            u32 point = (u32)unit;
            if (unit >= 0xD800 && unit <= 0xDBFF) {
                const char* back = r->c;
                int         low  = -1;
                if (r->end - r->c >= 2 && r->c[0] == '\\' && r->c[1] == 'u') {
                    r->c += 2;
                    low = hex_digits(r);
                }
                if (low >= 0xDC00 && low <= 0xDFFF) {
                    point = 0x10000 + (((u32)unit - 0xD800) << 10) + ((u32)low - 0xDC00);
                } else {
                    r->c  = back;
                    point = 0xFFFD;
                }
            } else if (unit >= 0xDC00 && unit <= 0xDFFF) {
                point = 0xFFFD;
            }
            add_code_point(&bytes, point);
            break;
        }
        default:
            goto fail;
        }
    }
    r->c++;
    *length = bytes.length;
    *string = arena_take(r->arena, bytes.length + 1);
    if (bytes.length > 0) memcpy(*string, bytes.chars, bytes.length);
    (*string)[bytes.length] = '\0';
    free(bytes.chars);
    return true;
fail:
    free(bytes.chars);
    return false;
}

static bool is_digit(Reader* r) { return r->c < r->end && *r->c >= '0' && *r->c <= '9'; }

static bool read_number(Reader* r, Json* value) {
    const char* start = r->c;
    if (r->c < r->end && *r->c == '-') r->c++;
    if (!is_digit(r)) return false;
    if (*r->c == '0') r->c++;
    else while (is_digit(r)) r->c++;
    if (r->c < r->end && *r->c == '.') {
        r->c++;
        if (!is_digit(r)) return false;
        while (is_digit(r)) r->c++;
    }
    if (r->c < r->end && (*r->c == 'e' || *r->c == 'E')) {
        r->c++;
        if (r->c < r->end && (*r->c == '+' || *r->c == '-')) r->c++;
        if (!is_digit(r)) return false;
        while (is_digit(r)) r->c++;
    }
    size_t length = (size_t)(r->c - start);
    char   buffer[64];
    if (length >= sizeof buffer) {
        char* copy = malloc(length + 1);
        if (copy == NULL) abort();
        memcpy(copy, start, length);
        copy[length]  = '\0';
        value->number = strtod(copy, NULL);
        free(copy);
    } else {
        memcpy(buffer, start, length);
        buffer[length] = '\0';
        value->number  = strtod(buffer, NULL);
    }
    value->type        = JSON_NUMBER;
    value->text        = start;
    value->text_length = length;
    return true;
}

static bool read_value(Reader* r, Json* value);

static bool read_array(Reader* r, Json* value) {
    r->c++;
    Bytes items = {0};
    int   count = 0;
    skip_space(r);
    if (r->c < r->end && *r->c == ']') {
        r->c++;
    } else {
        while (true) {
            Json item = {0};
            if (!read_value(r, &item)) goto fail;
            bytes_add(&items, &item, sizeof item);
            count++;
            skip_space(r);
            if (r->c < r->end && *r->c == ',') { r->c++; continue; }
            if (r->c < r->end && *r->c == ']') { r->c++; break; }
            goto fail;
        }
    }
    value->type  = JSON_ARRAY;
    value->count = count;
    value->items = arena_take(r->arena, sizeof(Json) * (size_t)count + 1);
    if (count > 0) memcpy(value->items, items.chars, sizeof(Json) * (size_t)count);
    free(items.chars);
    return true;
fail:
    free(items.chars);
    return false;
}

static bool read_object(Reader* r, Json* value) {
    r->c++;
    Bytes members = {0};
    int   count   = 0;
    skip_space(r);
    if (r->c < r->end && *r->c == '}') {
        r->c++;
    } else {
        while (true) {
            JsonMember member = {0};
            char*      key;
            skip_space(r);
            if (!read_string(r, &key, &member.key_length)) goto fail;
            member.key = key;
            skip_space(r);
            if (r->c >= r->end || *r->c != ':') goto fail;
            r->c++;
            member.value = arena_take(r->arena, sizeof(Json));
            *member.value = (Json){0};
            if (!read_value(r, member.value)) goto fail;
            bytes_add(&members, &member, sizeof member);
            count++;
            skip_space(r);
            if (r->c < r->end && *r->c == ',') { r->c++; continue; }
            if (r->c < r->end && *r->c == '}') { r->c++; break; }
            goto fail;
        }
    }
    value->type    = JSON_OBJECT;
    value->count   = count;
    value->members = arena_take(r->arena, sizeof(JsonMember) * (size_t)count + 1);
    if (count > 0) memcpy(value->members, members.chars, sizeof(JsonMember) * (size_t)count);
    free(members.chars);
    return true;
fail:
    free(members.chars);
    return false;
}

static bool read_value(Reader* r, Json* value) {
    skip_space(r);
    if (r->c >= r->end) return false;
    if (++r->depth > MOST_DEPTH) return false;
    bool read;
    switch (*r->c) {
    case '{': read = read_object(r, value); break;
    case '[': read = read_array(r, value); break;
    case '"': value->type = JSON_STRING, read = read_string(r, &value->string, &value->length); break;
    case 't': value->type = JSON_TRUE, read = take(r, "true"); break;
    case 'f': value->type = JSON_FALSE, read = take(r, "false"); break;
    case 'n': value->type = JSON_NULL, read = take(r, "null"); break;
    default:  read = read_number(r, value); break;
    }
    r->depth--;
    return read;
}

Json* json_parse(JsonArena* arena, const char* text, size_t length) {
    Reader r     = {.arena = arena, .c = text, .end = text + length};
    Json*  value = arena_take(arena, sizeof(Json));
    *value       = (Json){0};
    if (!read_value(&r, value)) return NULL;
    skip_space(&r);
    return r.c == r.end ? value : NULL;
}

const Json* json_get(const Json* object, const char* key) {
    if (object == NULL || object->type != JSON_OBJECT) return NULL;
    size_t length = strlen(key);
    for (int i = object->count - 1; i >= 0; i--) { /* the last one wins, as in JavaScript */
        const JsonMember* member = &object->members[i];
        if (member->key_length == length && memcmp(member->key, key, length) == 0) return member->value;
    }
    return NULL;
}

const char* json_string(const Json* value) {
    return value != NULL && value->type == JSON_STRING ? value->string : NULL;
}

bool json_int(const Json* value, int* number) {
    if (value == NULL || value->type != JSON_NUMBER) return false;
    double n = value->number;
    if (!(n >= -2147483648.0 && n <= 2147483647.0) || n != floor(n)) return false;
    *number = (int)n;
    return true;
}

/* ── Writing ── */

static void add(JsonWriter* w, const char* data, size_t length) {
    if (w->length + length + 1 > w->capacity) {
        size_t capacity = w->capacity < 256 ? 256 : w->capacity;
        while (w->length + length + 1 > capacity) capacity *= 2;
        w->chars    = realloc(w->chars, capacity);
        if (w->chars == NULL) abort();
        w->capacity = capacity;
    }
    memcpy(w->chars + w->length, data, length);
    w->length += length;
    w->chars[w->length] = '\0';
}

static void add_string(JsonWriter* w, const char* text) { add(w, text, strlen(text)); }

void json_writer_free(JsonWriter* writer) {
    free(writer->chars);
    *writer = (JsonWriter){0};
}

char* json_take(JsonWriter* writer) {
    if (writer->chars == NULL) add(writer, "", 0);
    char* text = writer->chars;
    *writer    = (JsonWriter){0};
    return text;
}

/* Puts the comma before a value, if one came before it in the same array or object. */
static void before_value(JsonWriter* w) {
    if (w->after_key) {
        w->after_key = false;
        return;
    }
    if (w->depth == 0 || w->depth > 32) return;
    u32 bit = 1u << (w->depth - 1);
    if (w->has_items & bit) add(w, ",", 1);
    w->has_items |= bit;
}

static void begin(JsonWriter* w, const char* bracket) {
    before_value(w);
    add_string(w, bracket);
    w->depth++;
    if (w->depth <= 32) w->has_items &= ~(1u << (w->depth - 1));
}

static void end(JsonWriter* w, const char* bracket) {
    add_string(w, bracket);
    w->depth--;
}

void json_begin_object(JsonWriter* writer) { begin(writer, "{"); }
void json_end_object(JsonWriter* writer) { end(writer, "}"); }
void json_begin_array(JsonWriter* writer) { begin(writer, "["); }
void json_end_array(JsonWriter* writer) { end(writer, "]"); }

static void write_string(JsonWriter* w, const char* chars, size_t length) {
    static const char hex[] = "0123456789abcdef";
    add(w, "\"", 1);
    const unsigned char* c   = (const unsigned char*)chars;
    const unsigned char* end = c + length;
    while (c < end) {
        if (*c == '"' || *c == '\\') {
            char escaped[2] = {'\\', (char)*c};
            add(w, escaped, 2);
            c++;
        } else if (*c < 0x20 || *c == 0x7F) {
            const char* name = *c == '\n' ? "\\n" : *c == '\r' ? "\\r" : *c == '\t' ? "\\t" : NULL;
            if (name != NULL) {
                add_string(w, name);
            } else {
                char escaped[6] = {'\\', 'u', '0', '0', hex[*c >> 4], hex[*c & 15]};
                add(w, escaped, 6);
            }
            c++;
        } else {
            size_t size = utf8_size(c, end);
            if (size == 0) {
                add_string(w, "\xEF\xBF\xBD"); /* U+FFFD for a byte that isn't UTF-8 */
                c++;
            } else {
                add(w, (const char*)c, size);
                c += size;
            }
        }
    }
    add(w, "\"", 1);
}

void json_key(JsonWriter* writer, const char* key) {
    before_value(writer);
    write_string(writer, key, strlen(key));
    add(writer, ":", 1);
    writer->after_key = true; /* the value that comes next has no comma before it */
}

void json_add_string(JsonWriter* writer, const char* chars, size_t length) {
    before_value(writer);
    write_string(writer, chars, length);
}

void json_add_text(JsonWriter* writer, const char* text) {
    json_add_string(writer, text != NULL ? text : "", text != NULL ? strlen(text) : 0);
}

void json_add_int(JsonWriter* writer, long long number) {
    char buffer[32];
    snprintf(buffer, sizeof buffer, "%lld", number);
    before_value(writer);
    add_string(writer, buffer);
}

void json_add_bool(JsonWriter* writer, bool value) {
    before_value(writer);
    add_string(writer, value ? "true" : "false");
}

void json_add_null(JsonWriter* writer) {
    before_value(writer);
    add_string(writer, "null");
}

void json_add_raw(JsonWriter* writer, const char* json) {
    before_value(writer);
    add_string(writer, json);
}

void json_add_value(JsonWriter* writer, const Json* value) {
    if (value == NULL) {
        json_add_null(writer);
        return;
    }
    switch (value->type) {
    case JSON_NULL:   json_add_null(writer); break;
    case JSON_FALSE:  json_add_bool(writer, false); break;
    case JSON_TRUE:   json_add_bool(writer, true); break;
    case JSON_NUMBER:
        before_value(writer);
        add(writer, value->text, value->text_length);
        break;
    case JSON_STRING: json_add_string(writer, value->string, value->length); break;
    case JSON_ARRAY:
        json_begin_array(writer);
        for (int i = 0; i < value->count; i++) json_add_value(writer, &value->items[i]);
        json_end_array(writer);
        break;
    case JSON_OBJECT:
        json_begin_object(writer);
        for (int i = 0; i < value->count; i++) {
            json_key(writer, value->members[i].key);
            json_add_value(writer, value->members[i].value);
        }
        json_end_object(writer);
        break;
    }
}
