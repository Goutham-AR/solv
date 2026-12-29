#include "client.h"
#include "library_parts.h"
#include "object.h"
#include "tasks.h"
#include <signal.h>
#include <stdlib.h>
#include <string.h>

/*
 * The parts of std.http that are written in C: requests, which go to client.c, and what Solv
 * can't do itself with the bytes of a string. The rest of it is std/http.slv, and the sockets
 * of the server are in library_net.c.
 */

/* ── The client, as a source of the tasks ── */

typedef struct {
    Source  source;
    Client* client;
} Requests;

static Requests* requests; /* of the VM that makes requests, or NULL */

static int requests_count(Source* self) { return client_count(((Requests*)self)->client); }
static void requests_watches(Source* self, Watch* into) { client_watches(((Requests*)self)->client, into); }
static double requests_timeout(Source* self) { return client_timeout(((Requests*)self)->client); }
static bool requests_busy(Source* self) { return client_busy(((Requests*)self)->client); }

static void requests_free(Source* self) {
    client_free(((Requests*)self)->client);
    free(self);
    requests = NULL;
}

/* The position of a field of a struct. */
static int field_at(const ObjInstance* instance, const char* name) {
    const ObjStruct* type = instance->type;
    for (int i = 0; i < type->field_count; i++) {
        if (strcmp(type->fields[i].name->chars, name) == 0) return i;
    }
    return -1;
}

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

/* The headers of a reply in a map, their names in small letters. Two with the same name are joined with ", ". */
static void fill_headers(VM* vm, ObjMap* headers, const char* lines, size_t length) {
    size_t at = 0;
    while (at < length) {
        size_t end = at;
        while (end < length && lines[end] != '\n') end++;
        size_t line_end = end > at && lines[end - 1] == '\r' ? end - 1 : end;
        const char* colon = memchr(lines + at, ':', line_end - at);
        if (colon != NULL && colon > lines + at) {
            size_t name_length = (size_t)(colon - (lines + at));
            char*  name        = malloc(name_length + 1);
            if (name == NULL) break;
            for (size_t i = 0; i < name_length; i++) name[i] = lower(lines[at + i]);
            const char* value = colon + 1;
            while (value < lines + line_end && (*value == ' ' || *value == '\t')) value++;
            const char* value_end = lines + line_end;
            while (value_end > value && (value_end[-1] == ' ' || value_end[-1] == '\t')) value_end--;
            Value key = string_value(vm, name, (int)name_length);
            free(name);
            vm_keep(vm, key); /* while the value is made */
            Value  text     = string_value(vm, value, (int)(value_end - value));
            Value* existing = map_find(&headers->map, key);
            if (existing != NULL) {
                vm_keep(vm, text);
                const ObjString* before = AS_STRING(*existing);
                const ObjString* after  = AS_STRING(text);
                size_t           size   = (size_t)before->length + 2 + (size_t)after->length;
                char*            joined = malloc(size);
                if (joined != NULL) {
                    memcpy(joined, before->chars, (size_t)before->length);
                    memcpy(joined + before->length, ", ", 2);
                    memcpy(joined + before->length + 2, after->chars, (size_t)after->length);
                    text = string_value(vm, joined, (int)size);
                    free(joined);
                }
                vm_let_go(vm, 1);
            }
            map_set(&vm->heap, &headers->map, key, text);
            vm_let_go(vm, 1);
        }
        at = end + 1;
    }
}

/* Puts a reply into the Response that the task waits with, and wakes it with nil, or with what went wrong. */
static void answer(VM* vm, ObjTask* task, ClientReply* reply) {
    if (!reply->ok) {
        tasks_wake(vm, task, string_value(vm, reply->error, (int)strlen(reply->error)));
        return;
    }
    ObjInstance* response = AS_INSTANCE(task->sending);
    int          status   = field_at(response, "status");
    int          headers  = field_at(response, "headers");
    int          body     = field_at(response, "body");
    if (reply->body_length > STRING_LENGTH_MAX || reply->headers_length > STRING_LENGTH_MAX) {
        const char* why = "the answer is too long for a string";
        tasks_wake(vm, task, string_value(vm, why, (int)strlen(why)));
        return;
    }
    response->fields[status] = NUMBER_VAL(reply->status);
    ObjMap* map               = new_map(&vm->heap); /* the Response keeps it */
    response->fields[headers] = OBJ_VAL(map);
    fill_headers(vm, map, reply->headers != NULL ? reply->headers : "", reply->headers_length);
    response->fields[body] = string_value(vm, reply->body != NULL ? reply->body : "", (int)reply->body_length);
    tasks_wake(vm, task, NIL_VAL);
}

static void requests_ready(VM* vm, Source* self, const Watch* watches) {
    Client* client = ((Requests*)self)->client;
    client_ready(client, watches);
    void*       owner;
    ClientReply reply;
    while (client_finished(client, &owner, &reply)) {
        answer(vm, owner, &reply);
        free(reply.headers);
        free(reply.body);
    }
}

/* ── perform ── */

/* An error of perform(), which http.request gives as Err. */
static bool fail(VM* vm, Value* result, const char* format, const char* detail) {
    char text[700];
    snprintf(text, sizeof text, format, detail);
    *result = string_value(vm, text, (int)strlen(text));
    return true;
}

/*
 * perform(method, url, headers, body, timeout, into) -> string?: makes the request, while the
 * task waits, and puts the answer into `into`, a Response. Or it says what went wrong.
 */
static bool http_perform(VM* vm, const Value* args, Value* result) {
    const char* function = "http.request";
    if (!need_string(vm, function, args[0]) || !need_string(vm, function, args[1]) || !need_map(vm, function, args[2]) ||
        !need_string(vm, function, args[3]) || !need_number(vm, function, args[4]))
        return false;
    if (!IS_INSTANCE(args[5]) || field_at(AS_INSTANCE(args[5]), "status") < 0) return vm_error(vm, "%s needs a Response", function);
    const char* method = AS_CSTRING(args[0]);
    const char* url    = AS_CSTRING(args[1]);
    for (const char* c = method; *c != '\0'; c++) {
        if (!(*c >= 'A' && *c <= 'Z')) return fail(vm, result, "%s isn't a method of HTTP, such as GET or POST", method);
    }
    if (method[0] == '\0') return fail(vm, result, "the method of a request to %s is empty", url);
    if (strcspn(url, " \r\n\t") != (size_t)AS_STRING(args[1])->length)
        return fail(vm, result, "\"%s\" isn't a URL: it can't have spaces or line breaks in it", url);
    double timeout = AS_NUMBER(args[4]);
    if (!(timeout >= 0)) return fail(vm, result, "the timeout of a request to %s can't be below 0 seconds", url);

    const Map*  map     = &AS_MAP(args[2])->map;
    char**      lines   = calloc((size_t)map->count + 1, sizeof(char*));
    int         count   = 0;
    bool        failed  = lines == NULL;
    char        problem[700] = "";
    for (int i = 0; i < map->count && !failed; i++) {
        Value key = map->entries[i].key, value = map->entries[i].value;
        if (!IS_STRING(key) || !IS_STRING(value)) {
            snprintf(problem, sizeof problem, "can't send a header to %s whose name or value isn't a string", url);
            break;
        }
        const ObjString* name = AS_STRING(key);
        const ObjString* text = AS_STRING(value);
        if (name->length == 0 || strcspn(name->chars, " \t\r\n:") != (size_t)name->length) {
            snprintf(problem, sizeof problem, "can't send the header \"%.100s\" to %s: a name can't be empty or have a space, ':' or a line break in it",
                     name->chars, url);
            break;
        }
        if (strcspn(text->chars, "\r\n") != (size_t)text->length) {
            snprintf(problem, sizeof problem, "can't send the header \"%.100s\" to %s: its value has a line break in it", name->chars, url);
            break;
        }
        size_t size = (size_t)name->length + 2 + (size_t)text->length + 1;
        lines[count] = malloc(size);
        if (lines[count] == NULL) {
            failed = true;
            break;
        }
        /* "Name;" is how libcurl sends a header with an empty value */
        if (text->length == 0) snprintf(lines[count], size, "%s;", name->chars);
        else                   snprintf(lines[count], size, "%s: %s", name->chars, text->chars);
        count++;
    }
    char error[700] = "";
    bool started    = false;
    if (!failed && problem[0] == '\0') {
        if (requests == NULL) {
            Client* client = client_new(error, sizeof error);
            if (client != NULL) {
                requests = calloc(1, sizeof(Requests));
                if (requests == NULL) {
                    client_free(client);
                    snprintf(error, sizeof error, "no memory left");
                } else {
                    requests->client = client;
                    requests->source = (Source){requests_count, requests_watches, requests_timeout, requests_ready,
                                                requests_busy, requests_free, NULL};
                    tasks_add_source(vm, &requests->source);
                    signal(SIGPIPE, SIG_IGN); /* a server that goes away is an error of the request */
                }
            }
        }
        if (requests != NULL) {
            const ObjString* body    = AS_STRING(args[3]);
            ClientRequest    request = {.method = method, .url = url, .headers = (const char* const*)lines,
                                        .header_count = count, .body = body->chars, .body_length = (size_t)body->length,
                                        .timeout = timeout};
            started = client_start(requests->client, &request, tasks_current(vm), error, sizeof error);
        }
    }
    for (int i = 0; i < count; i++) free(lines[i]);
    free(lines);
    if (failed) return fail(vm, result, "no memory left for a request to %s", url);
    if (problem[0] != '\0') return fail(vm, result, "%s", problem);
    if (!started) return fail(vm, result, "%s", error);
    return tasks_wait_source(vm, args[5]);
}

/* ── Bytes ── */

/* Solv counts characters, and HTTP counts bytes. These count bytes, from 0. */

static bool need_position(VM* vm, const char* function, Value value, double* into) {
    if (!need_number(vm, function, value) || !need_whole(vm, function, "the position", AS_NUMBER(value))) return false;
    *into = AS_NUMBER(value);
    return true;
}

/* byte_count(s) -> number */
static bool http_byte_count(VM* vm, const Value* args, Value* result) {
    if (!need_string(vm, "http.byte_count", args[0])) return false;
    *result = NUMBER_VAL(AS_STRING(args[0])->length);
    return true;
}

/* byte_slice(s, start, end) -> string: clamped to the string. */
static bool http_byte_slice(VM* vm, const Value* args, Value* result) {
    double start, end;
    if (!need_string(vm, "http.byte_slice", args[0]) || !need_position(vm, "http.byte_slice", args[1], &start) ||
        !need_position(vm, "http.byte_slice", args[2], &end))
        return false;
    const ObjString* text = AS_STRING(args[0]);
    if (start < 0) start = 0;
    if (end > text->length) end = text->length;
    if (end < start) end = start;
    if (start == 0 && end == text->length) *result = args[0];
    else                                   *result = string_value(vm, text->chars + (int)start, (int)(end - start));
    return true;
}

/* byte_find(s, part, from) -> number?: where part is first, from `from` on, or nil. */
static bool http_byte_find(VM* vm, const Value* args, Value* result) {
    double from;
    if (!need_string(vm, "http.byte_find", args[0]) || !need_string(vm, "http.byte_find", args[1]) ||
        !need_position(vm, "http.byte_find", args[2], &from))
        return false;
    const ObjString* text = AS_STRING(args[0]);
    const ObjString* part = AS_STRING(args[1]);
    *result               = NIL_VAL;
    if (from < 0) from = 0;
    if (part->length == 0 || from + part->length > text->length) return true;
    const char* end = text->chars + text->length - part->length;
    for (const char* at = text->chars + (int)from; at <= end; at++) {
        at = memchr(at, part->chars[0], (size_t)(end - at) + 1);
        if (at == NULL) break;
        if (memcmp(at, part->chars, (size_t)part->length) == 0) {
            *result = NUMBER_VAL((double)(at - text->chars));
            break;
        }
    }
    return true;
}

static int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* decode(s, plus_is_space) -> string?: with each %XX as its byte, and '+' as a space if asked. nil if a % isn't followed by two hex digits. */
static bool http_decode(VM* vm, const Value* args, Value* result) {
    if (!need_string(vm, "http.decode", args[0])) return false;
    const ObjString* text      = AS_STRING(args[0]);
    bool             plus      = IS_BOOL(args[1]) && AS_BOOL(args[1]);
    if (memchr(text->chars, '%', (size_t)text->length) == NULL && (!plus || memchr(text->chars, '+', (size_t)text->length) == NULL)) {
        *result = args[0];
        return true;
    }
    char* decoded = malloc((size_t)text->length + 1);
    if (decoded == NULL) return vm_error(vm, "http.decode: no memory left");
    int length = 0;
    for (int i = 0; i < text->length; i++) {
        char c = text->chars[i];
        if (c == '+' && plus) {
            decoded[length++] = ' ';
        } else if (c == '%') {
            int high = i + 2 < text->length ? hex_value(text->chars[i + 1]) : -1;
            int low  = high >= 0 ? hex_value(text->chars[i + 2]) : -1;
            if (low < 0) {
                free(decoded);
                *result = NIL_VAL;
                return true;
            }
            decoded[length++] = (char)(high * 16 + low);
            i += 2;
        } else {
            decoded[length++] = c;
        }
    }
    *result = string_value(vm, decoded, length);
    free(decoded);
    return true;
}

/* print_error(text): on stderr, where runtime errors go. */
static bool http_print_error(VM* vm, const Value* args, Value* result) {
    if (!need_string(vm, "http.print_error", args[0])) return false;
    fflush(stdout);
    fwrite(AS_CSTRING(args[0]), 1, (size_t)AS_STRING(args[0])->length, stderr);
    fflush(stderr);
    *result = NIL_VAL;
    return true;
}

/* failure(task) -> string: the whole runtime error of a task that failed, with its stack trace. */
static bool http_failure(VM* vm, const Value* args, Value* result) {
    if (!need_task(vm, "http.failure", args[0])) return false;
    const ObjTask* task = AS_TASK(args[0]);
    if (task->state != TASK_FAILED || task->error == NULL) *result = string_value(vm, "", 0);
    else                                                   *result = string_value(vm, task->error, (int)task->error_length);
    return true;
}

const LibraryFunction http_functions[] = {
    {"perform", http_perform},         {"byte_count", http_byte_count}, {"byte_slice", http_byte_slice},
    {"byte_find", http_byte_find},     {"decode", http_decode},         {"print_error", http_print_error},
    {"failure", http_failure},         {NULL, NULL},
};
