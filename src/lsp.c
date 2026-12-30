#include "lsp.h"
#include "compiler.h"
#include "heap.h"
#include "index.h"
#include "json.h"
#include "library.h"
#include "type_errors.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/*
 * The language server. It reads messages of the Language Server Protocol from stdin and
 * answers on stdout, one at a time.
 *
 * Every check runs in a child process, see run_job(), which compiles a file with the
 * texts that the editor has open in place of those that are saved, and writes what it
 * found to a pipe. A program that crashes the compiler or takes too long then can't
 * stop the server: after a second it gives up, says so in the log, and goes on. The
 * compiler is the same as for `solv check`, with the errors passed to a Reporter in
 * place of stderr, and an Index that learns what the names stand for.
 *
 * Diagnostics are sent for a file and each module that it uses, after the messages that
 * came in at once are handled. A file can be a module of several that are open: it
 * gets the errors that any of them find in it.
 *
 * To answer a hover, a definition or a completion, the types must be checked, and the
 * checker only runs on a program without syntax errors. So the lines with these are
 * made blank, as often as needed, see repair(). For a completion, the name at the
 * cursor is replaced by one that nothing defines, and the checker tells what it knew
 * when it got to that name, see index.c.
 */

#define SENTINEL        "__solv_complete__"
#define SENTINEL_LENGTH ((int)sizeof(SENTINEL) - 1)
#define MOST_MESSAGE    (64 * 1024 * 1024)
#define JOB_SECONDS     1

/* Error codes of the protocol */
enum {
    PARSE_ERROR            = -32700,
    INVALID_REQUEST        = -32600,
    METHOD_NOT_FOUND       = -32601,
    INVALID_PARAMS         = -32602,
    SERVER_NOT_INITIALIZED = -32002,
};

static const char* const keywords[] = {"and", "as", "break", "continue", "def", "else", "enum", "false", "for", "if", "in",
                                       "match", "needs", "nil", "or", "pub", "return", "struct", "true", "use", "while", NULL};

/* ── Small things ── */

static void* allocate(size_t size) {
    void* memory = malloc(size > 0 ? size : 1);
    if (memory == NULL) abort();
    return memory;
}

static char* copy_of(const char* text, size_t length) {
    char* copy = allocate(length + 1);
    memcpy(copy, text, length);
    copy[length] = '\0';
    return copy;
}

static char* duplicate(const char* text) { return copy_of(text, strlen(text)); }

static bool starts_with(const char* text, const char* start) { return strncmp(text, start, strlen(start)) == 0; }

static bool ends_with(const char* text, const char* end) {
    size_t length = strlen(text), end_length = strlen(end);
    return length >= end_length && strcmp(text + length - end_length, end) == 0;
}

/* A list of strings that owns them. */
typedef struct {
    char** items;
    int    count;
    int    capacity;
} Strings;

static void strings_add(Strings* list, char* string) {
    if (list->count == list->capacity) {
        list->capacity = list->capacity < 8 ? 8 : list->capacity * 2;
        list->items    = realloc(list->items, sizeof(char*) * (size_t)list->capacity);
        if (list->items == NULL) abort();
    }
    list->items[list->count++] = string;
}

static bool strings_has(const Strings* list, const char* string) {
    for (int i = 0; i < list->count; i++) {
        if (strcmp(list->items[i], string) == 0) return true;
    }
    return false;
}

static void strings_free(Strings* list) {
    for (int i = 0; i < list->count; i++) free(list->items[i]);
    free(list->items);
    *list = (Strings){0};
}

static int compare_strings(const void* a, const void* b) { return strcmp(*(char* const*)a, *(char* const*)b); }

/* Text that grows. */
typedef struct {
    char*  chars;
    size_t length;
    size_t capacity;
} Buffer;

static void buffer_add(Buffer* buffer, const char* data, size_t length) {
    if (buffer->length + length + 1 > buffer->capacity) {
        size_t capacity = buffer->capacity < 256 ? 256 : buffer->capacity;
        while (buffer->length + length + 1 > capacity) capacity *= 2;
        buffer->chars    = realloc(buffer->chars, capacity);
        if (buffer->chars == NULL) abort();
        buffer->capacity = capacity;
    }
    memcpy(buffer->chars + buffer->length, data, length);
    buffer->length += length;
    buffer->chars[buffer->length] = '\0';
}

static void buffer_add_string(Buffer* buffer, const char* text) { buffer_add(buffer, text, strlen(text)); }

/* The whole text of a file, or NULL. It ends at the first '\0', as programs do. */
static char* read_file(const char* path) {
    FILE* file = fopen(path, "rb");
    if (file == NULL) return NULL;
    Buffer buffer = {0};
    char   part[8192];
    size_t read;
    while ((read = fread(part, 1, sizeof part, file)) > 0) buffer_add(&buffer, part, read);
    fclose(file);
    if (buffer.chars == NULL) return duplicate("");
    return buffer.chars;
}

/* ── The log ── */

static FILE* log_file;

static void say(const char* format, ...) {
    if (log_file == NULL) return;
    time_t    now = time(NULL);
    struct tm local;
    char      stamp[32];
    localtime_r(&now, &local);
    strftime(stamp, sizeof stamp, "%H:%M:%S", &local);
    fprintf(log_file, "[%s] ", stamp);
    va_list arguments;
    va_start(arguments, format);
    vfprintf(log_file, format, arguments);
    va_end(arguments);
    fputc('\n', log_file);
    fflush(log_file);
}

static double seconds_now(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)now.tv_sec + (double)now.tv_nsec / 1e9;
}

/* ── Paths and URIs ── */

static int hex_value(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* The path of a file: URI, or NULL for another kind of URI. */
static char* path_of_uri(const char* uri) {
    if (!starts_with(uri, "file://")) return NULL;
    const char* c = uri + strlen("file://");
    if (*c != '/') { /* file://host/path */
        c = strchr(c, '/');
        if (c == NULL) return NULL;
    }
    Buffer path = {0};
    for (; *c != '\0' && *c != '?' && *c != '#'; c++) {
        if (*c == '%' && hex_value(c[1]) >= 0 && hex_value(c[2]) >= 0) {
            char byte = (char)(hex_value(c[1]) * 16 + hex_value(c[2]));
            if (byte == '\0') {
                free(path.chars);
                return NULL;
            }
            buffer_add(&path, &byte, 1);
            c += 2;
        } else {
            buffer_add(&path, c, 1);
        }
    }
    if (path.chars == NULL) return NULL;
    return path.chars;
}

static char* uri_of_path(const char* path) {
    static const char hex[] = "0123456789ABCDEF";
    Buffer            uri   = {0};
    buffer_add_string(&uri, "file://");
    for (const unsigned char* c = (const unsigned char*)path; *c != '\0'; c++) {
        bool plain = (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || strchr("/-._~", *c) != NULL;
        if (plain) {
            buffer_add(&uri, (const char*)c, 1);
        } else {
            char escaped[3] = {'%', hex[*c >> 4], hex[*c & 15]};
            buffer_add(&uri, escaped, 3);
        }
    }
    return uri.chars;
}

/* The path of a file from the root, with no "..", and with the links followed if it is there. */
static char* full_path(const char* path) {
    char real[PATH_MAX];
    if (realpath(path, real) != NULL) return duplicate(real);
    if (path[0] == '/') return duplicate(path);
    char folder[PATH_MAX];
    if (getcwd(folder, sizeof folder) == NULL) return duplicate(path);
    Buffer joined = {0};
    buffer_add_string(&joined, folder);
    buffer_add_string(&joined, "/");
    buffer_add_string(&joined, path);
    return joined.chars;
}

/* The path that `solv check` would be given in the current folder: from there if it is in it. */
static const char* path_from_here(const char* path) {
    static char folder[PATH_MAX];
    if (getcwd(folder, sizeof folder) == NULL) return path;
    size_t length = strlen(folder);
    if (length > 1 && strncmp(path, folder, length) == 0 && path[length] == '/') return path + length + 1;
    return path;
}

/* ── The standard library, as files that an editor can open ── */

static char* library_folder; /* where the modules are written, or NULL */

static void write_library(void) {
    const char* base = getenv("SOLV_CACHE");
    Buffer      folder = {0};
    if (base != NULL && base[0] != '\0') {
        buffer_add_string(&folder, base);
    } else if ((base = getenv("XDG_CACHE_HOME")) != NULL && base[0] == '/') {
        buffer_add_string(&folder, base);
        buffer_add_string(&folder, "/solv");
    } else if ((base = getenv("HOME")) != NULL && base[0] != '\0') {
        buffer_add_string(&folder, base);
        buffer_add_string(&folder, "/.cache/solv");
    } else {
        return;
    }
    buffer_add_string(&folder, "/std");
    /* Makes each folder on the way. */
    for (char* c = folder.chars + 1; *c != '\0'; c++) {
        if (*c != '/') continue;
        *c = '\0';
        mkdir(folder.chars, 0755);
        *c = '/';
    }
    mkdir(folder.chars, 0755);

    for (int i = 0; library_module(i) != NULL; i++) {
        const char* name   = library_module(i);
        const char* source = library_source(name);
        Buffer      path   = {0};
        buffer_add_string(&path, folder.chars);
        buffer_add_string(&path, "/");
        buffer_add_string(&path, name);
        buffer_add_string(&path, ".slv");
        char* old = read_file(path.chars);
        if (old == NULL || strcmp(old, source) != 0) {
            FILE* file = fopen(path.chars, "wb");
            if (file == NULL || fwrite(source, 1, strlen(source), file) != strlen(source)) say("could not write %s", path.chars);
            if (file != NULL) fclose(file);
        }
        free(old);
        free(path.chars);
    }
    library_folder = full_path(folder.chars);
    free(folder.chars);
    say("the standard library is in %s", library_folder);
}

/* The name of the module of the standard library at `path`, as in "math", or NULL. */
static char* library_name_of(const char* path) {
    if (library_folder == NULL || path == NULL) return NULL;
    size_t length = strlen(library_folder);
    if (strncmp(path, library_folder, length) != 0 || path[length] != '/' || !ends_with(path, ".slv")) return NULL;
    char* name = copy_of(path + length + 1, strlen(path + length + 1) - strlen(".slv"));
    if (library_source(name) == NULL) {
        free(name);
        return NULL;
    }
    return name;
}

static char* library_uri(const char* module_path) { /* as in "std.math" */
    if (library_folder == NULL || !starts_with(module_path, "std.")) return NULL;
    Buffer path = {0};
    buffer_add_string(&path, library_folder);
    buffer_add_string(&path, "/");
    buffer_add_string(&path, module_path + strlen("std."));
    buffer_add_string(&path, ".slv");
    char* uri = uri_of_path(path.chars);
    free(path.chars);
    return uri;
}

/* ── Documents: the files that are open ── */

/* The errors that a check of one document has found in one file. */
typedef struct {
    char*   uri;
    Strings items; /* the diagnostics, as JSON */
} Found;

typedef struct {
    char*  uri;
    char*  path;      /* full, or NULL if it isn't a file */
    char*  text;
    char*  library;   /* the name of the module if it is one of the standard library */
    bool   is_dirty;  /* it has to be checked again */
    Found* found;     /* by the last check */
    int    found_count;
} Document;

/* What has been sent for a file. */
typedef struct {
    char* uri;
    char* json;
} Sent;

typedef struct {
    Document* documents;
    int       count;
    int       capacity;
    Sent*     sent;
    int       sent_count;
    int       sent_capacity;
    bool      initialized;
    bool      shut_down;
    bool      in_bytes; /* positions count bytes, not UTF-16 units */
} Server;

static Server server;

static Document* find_document(const char* uri) {
    for (int i = 0; i < server.count; i++) {
        if (strcmp(server.documents[i].uri, uri) == 0) return &server.documents[i];
    }
    return NULL;
}

static const Document* document_with_path(const char* path) {
    for (int i = 0; i < server.count; i++) {
        if (server.documents[i].path != NULL && strcmp(server.documents[i].path, path) == 0) return &server.documents[i];
    }
    return NULL;
}

static void free_found(Document* document) {
    for (int i = 0; i < document->found_count; i++) {
        free(document->found[i].uri);
        strings_free(&document->found[i].items);
    }
    free(document->found);
    document->found       = NULL;
    document->found_count = 0;
}

static bool has_found(const Document* document, const char* uri) {
    for (int i = 0; i < document->found_count; i++) {
        if (strcmp(document->found[i].uri, uri) == 0) return true;
    }
    return false;
}

/* ── Talking ── */

static void send_text(const char* body) {
    char   header[64];
    size_t length = strlen(body);
    int    header_length = snprintf(header, sizeof header, "Content-Length: %zu\r\n\r\n", length);
    const char* parts[2]   = {header, body};
    size_t      lengths[2] = {(size_t)header_length, length};
    for (int i = 0; i < 2; i++) {
        const char* c    = parts[i];
        size_t      left = lengths[i];
        while (left > 0) {
            ssize_t written = write(STDOUT_FILENO, c, left);
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0) {
                say("could not write to stdout, so the editor is gone");
                exit(1);
            }
            c += written;
            left -= (size_t)written;
        }
    }
}

static void send(JsonWriter* writer) {
    char* body = json_take(writer);
    send_text(body);
    free(body);
}

static void begin_response(JsonWriter* w, const Json* id) {
    json_begin_object(w);
    json_key(w, "jsonrpc");
    json_add_text(w, "2.0");
    json_key(w, "id");
    json_add_value(w, id);
}

static void send_error(const Json* id, int code, const char* message) {
    JsonWriter w = {0};
    begin_response(&w, id);
    json_key(&w, "error");
    json_begin_object(&w);
    json_key(&w, "code");
    json_add_int(&w, code);
    json_key(&w, "message");
    json_add_text(&w, message);
    json_end_object(&w);
    json_end_object(&w);
    send(&w);
    say("answered with error %d: %s", code, message);
}

static void send_result(const Json* id, const char* result) {
    JsonWriter w = {0};
    begin_response(&w, id);
    json_key(&w, "result");
    json_add_raw(&w, result);
    json_end_object(&w);
    send(&w);
}

/* ── Reading messages ── */

typedef struct {
    char   data[65536];
    size_t start;
    size_t end;
    bool   at_end;
} Input;

static Input input;

/* Reads more into the buffer. Returns false at the end of the input. */
static bool fill(void) {
    if (input.at_end) return false;
    if (input.start > 0) {
        memmove(input.data, input.data + input.start, input.end - input.start);
        input.end -= input.start;
        input.start = 0;
    }
    if (input.end == sizeof input.data) return true;
    while (true) {
        ssize_t read_count = read(STDIN_FILENO, input.data + input.end, sizeof input.data - input.end);
        if (read_count < 0 && errno == EINTR) continue;
        if (read_count <= 0) {
            input.at_end = true;
            return false;
        }
        input.end += (size_t)read_count;
        return true;
    }
}

/* Whether more is there to read without waiting. */
static bool has_input(void) {
    if (input.start < input.end) return true;
    if (input.at_end) return false;
    struct pollfd poll_input = {.fd = STDIN_FILENO, .events = POLLIN};
    return poll(&poll_input, 1, 0) > 0;
}

/* A line of the header, without its "\r\n" or "\n". Returns NULL at the end of the input. */
static char* read_line(void) {
    Buffer line = {0};
    while (true) {
        if (input.start == input.end && !fill()) {
            free(line.chars);
            return NULL;
        }
        char* newline = memchr(input.data + input.start, '\n', input.end - input.start);
        size_t length = newline != NULL ? (size_t)(newline - input.data) - input.start : input.end - input.start;
        if (line.length + length < 8192) buffer_add(&line, input.data + input.start, length);
        input.start += length;
        if (newline != NULL) {
            input.start++;
            if (line.chars == NULL) buffer_add(&line, "", 0);
            if (line.length > 0 && line.chars[line.length - 1] == '\r') line.chars[--line.length] = '\0';
            return line.chars;
        }
    }
}

/* Reads `length` bytes, or skips them if `into` is NULL. Returns false at the end of the input. */
static bool read_body(char* into, size_t length) {
    size_t done = 0;
    while (done < length) {
        if (input.start == input.end && !fill()) return false;
        size_t part = input.end - input.start;
        if (part > length - done) part = length - done;
        if (into != NULL) memcpy(into + done, input.data + input.start, part);
        input.start += part;
        done += part;
    }
    return true;
}

/* The body of the next message, or NULL at the end of the input. */
static char* read_message(size_t* length) {
    while (true) {
        long long content_length = -1;
        bool      any_line       = false;
        char*     line;
        while ((line = read_line()) != NULL) {
            if (line[0] == '\0') {
                free(line);
                if (any_line) break;
                continue; /* blank lines between messages */
            }
            any_line = true;
            const char* colon = strchr(line, ':');
            if (colon != NULL && (size_t)(colon - line) == strlen("Content-Length") &&
                strncasecmp(line, "Content-Length", strlen("Content-Length")) == 0) {
                char* end;
                errno     = 0;
                long long value = strtoll(colon + 1, &end, 10);
                while (*end == ' ' || *end == '\t') end++;
                content_length = errno == 0 && *end == '\0' && value >= 0 ? value : -2;
            }
            free(line);
        }
        if (line == NULL) return NULL;
        if (content_length < 0) {
            say("a header without a Content-Length that can be read");
            continue;
        }
        if (content_length > MOST_MESSAGE) {
            say("a message of %lld bytes, which is too long", content_length);
            if (!read_body(NULL, (size_t)content_length)) return NULL;
            continue;
        }
        char* body = allocate((size_t)content_length + 1);
        if (!read_body(body, (size_t)content_length)) {
            free(body);
            return NULL;
        }
        body[content_length] = '\0';
        *length              = (size_t)content_length;
        return body;
    }
}

/* ── Jobs in a child process ── */

typedef void (*JobFunction)(void* argument, Buffer* out);

/*
 * Runs a job in a child process, and returns what it wrote, or NULL if it crashed or
 * didn't finish within a second, which the log tells.
 */
static char* run_job(JobFunction function, void* argument, const char* what) {
    int pipe_ends[2];
    if (pipe(pipe_ends) != 0) {
        say("could not make a pipe for %s", what);
        return NULL;
    }
    fflush(NULL);
    double start = seconds_now();
    pid_t  child = fork();
    if (child < 0) {
        close(pipe_ends[0]);
        close(pipe_ends[1]);
        say("could not start a process for %s", what);
        return NULL;
    }
    if (child == 0) {
        close(pipe_ends[0]);
        int nothing = open("/dev/null", O_RDWR);
        if (nothing >= 0) {
            dup2(nothing, STDIN_FILENO);
            dup2(nothing, STDOUT_FILENO);
            close(nothing);
        }
        signal(SIGPIPE, SIG_DFL);
        Buffer out = {0};
        function(argument, &out);
        for (size_t done = 0; done < out.length;) {
            ssize_t written = write(pipe_ends[1], out.chars + done, out.length - done);
            if (written < 0 && errno == EINTR) continue;
            if (written <= 0) _exit(1);
            done += (size_t)written;
        }
        _exit(0);
    }
    close(pipe_ends[1]);
    Buffer out       = {0};
    bool   gave_up   = false;
    while (true) {
        int left = (int)((start + JOB_SECONDS - seconds_now()) * 1000);
        if (left <= 0) {
            gave_up = true;
            break;
        }
        struct pollfd from_child = {.fd = pipe_ends[0], .events = POLLIN};
        int           ready      = poll(&from_child, 1, left);
        if (ready < 0 && errno == EINTR) continue;
        if (ready == 0) {
            gave_up = true;
            break;
        }
        char    part[16384];
        ssize_t read_count = read(pipe_ends[0], part, sizeof part);
        if (read_count < 0 && errno == EINTR) continue;
        if (read_count <= 0) break;
        buffer_add(&out, part, (size_t)read_count);
    }
    close(pipe_ends[0]);
    if (gave_up) kill(child, SIGKILL);
    int status = 0;
    while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}
    double took = seconds_now() - start;
    if (gave_up) {
        say("gave up on %s after %d second%s", what, JOB_SECONDS, JOB_SECONDS == 1 ? "" : "s");
        free(out.chars);
        return NULL;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        if (WIFSIGNALED(status)) say("%s crashed with signal %d", what, WTERMSIG(status));
        else                     say("%s failed", what);
        free(out.chars);
        return NULL;
    }
    say("%s took %.0f ms", what, took * 1000);
    if (out.chars == NULL) buffer_add(&out, "", 0);
    return out.chars;
}

/* ── Compiling, in the child ── */

/* A text of a module that counts in place of the one in the file. */
typedef struct {
    char* path; /* full */
    char* text;
} Replaced;

typedef struct {
    Replaced* items;
    int       count;
} Replacements;

static const char* replaced_text(const Replacements* replaced, const char* path) {
    for (int i = 0; replaced != NULL && i < replaced->count; i++) {
        if (strcmp(replaced->items[i].path, path) == 0) return replaced->items[i].text;
    }
    return NULL;
}

/* An error that a compile found, with where it is. */
typedef struct {
    char*    path;      /* full path of the module, NULL for the main file, or a name in the standard library */
    bool     in_library;
    int      line;      /* from 1 */
    bool     at_end;
    Position start;
    Position end;
    char*    message;
} FoundError;

typedef struct {
    FoundError* items;
    int          count;
    int          capacity;
    Strings      modules;     /* the full paths of all modules that were read */
    const Replacements* replaced;
    bool         before_check; /* no type has been checked yet */
} Compile;

static void add_error(Compile* compile, FoundError error) {
    if (compile->count == compile->capacity) {
        compile->capacity = compile->capacity < 8 ? 8 : compile->capacity * 2;
        compile->items    = realloc(compile->items, sizeof(FoundError) * (size_t)compile->capacity);
        if (compile->items == NULL) abort();
    }
    compile->items[compile->count++] = error;
}

static char* module_path(const char* path, bool* in_library) {
    *in_library = path != NULL && starts_with(path, "std.");
    if (path == NULL) return NULL;
    return *in_library ? duplicate(path) : full_path(path);
}

/* Where the scanner made an error token, whose `start` is its message. */
static const char* error_place(const char* source, const Error* error) {
    Scanner scanner;
    scanner_init(&scanner, source);
    while (true) {
        Token token = scanner_scan_token(&scanner);
        if (token.type == TokenError && token.start == error->token.start && token.line == error->token.line)
            return scanner.start;
        if (token.type == TokenEof || token.line > error->token.line) break;
    }
    /* At the start of its line, if it isn't found */
    const char* c = source;
    for (int line = 1; line < error->token.line && *c != '\0'; c++) {
        if (*c == '\n') line++;
    }
    return c;
}

static void report_error(void* context, const char* source, const char* path, const Error* error) {
    Compile*     compile = context;
    const Token* token   = &error->token;
    size_t       length  = strlen(source);
    const char*  start;
    int          size;
    Buffer       message = {0};
    if (token->type == TokenError) {
        start = error_place(source, error);
        size  = 0;
        buffer_add_string(&message, "Error: ");
    } else if (token->type == TokenEof || token->start < source || token->start > source + length) {
        start = source + length;
        size  = 0;
        buffer_add_string(&message, "Error at end: ");
    } else {
        start = token->start;
        size  = token->length;
        buffer_add_string(&message, "Error at '");
        buffer_add(&message, token->start, (size_t)token->length);
        buffer_add_string(&message, "': ");
    }
    buffer_add_string(&message, error->message);
    FoundError found = {.line = token->line, .at_end = token->type == TokenEof, .message = message.chars};
    found.path  = module_path(path, &found.in_library);
    found.start = index_position(source, (int)(start - source), server.in_bytes);
    found.end   = index_position(source, (int)(start + size - source), server.in_bytes);
    add_error(compile, found);
}

static void report_type_error(void* context, const char* source, const char* path, const TypeError* error, int line) {
    Compile*    compile = context;
    FoundError found   = {.line = line, .message = duplicate(error->message)};
    found.path          = module_path(path, &found.in_library);
    found.start         = index_position(source, (int)(error->start - source), server.in_bytes);
    found.end           = index_position(source, (int)(error->start + error->length - source), server.in_bytes);
    add_error(compile, found);
}

/* For OpenFiles: the text of a module as the editor has it. Also tells which modules were read. */
static const char* open_text(void* context, const char* path) {
    Compile* compile = context;
    char*    full    = full_path(path);
    if (!strings_has(&compile->modules, full)) strings_add(&compile->modules, duplicate(full));
    const char* text = replaced_text(compile->replaced, full);
    if (text == NULL) {
        const Document* document = document_with_path(full);
        if (document != NULL) text = document->text;
    }
    free(full);
    return text;
}

static void free_compile(Compile* compile) {
    for (int i = 0; i < compile->count; i++) {
        free(compile->items[i].path);
        free(compile->items[i].message);
    }
    free(compile->items);
    strings_free(&compile->modules);
    *compile = (Compile){0};
}

/*
 * Compiles a program as `solv check` would, with the main file at `path` (or none), and
 * collects its errors in `compile`. With an index, it learns about the names.
 */
static void compile_program(const char* path, const char* source, Compile* compile, Index* index) {
    Heap heap;
    heap_init(&heap);
    Session session;
    session_init(&session, &heap, false);
    Reporter  reporter   = {.error = report_error, .type_error = report_type_error, .context = compile};
    OpenFiles open_files = {.text_of = open_text, .context = compile};
    session.reporter     = &reporter;
    session.open_files   = &open_files;
    session.index        = index;
    if (path != NULL) session_open(&session, path_from_here(path));
    session_compile(&session, source);
    session_free(&session);
    heap_free(&heap);
}

/* ── Diagnostics ── */

static void write_range(JsonWriter* w, Position start, Position end) {
    json_key(w, "range");
    json_begin_object(w);
    json_key(w, "start");
    json_begin_object(w);
    json_key(w, "line");
    json_add_int(w, start.line);
    json_key(w, "character");
    json_add_int(w, start.character);
    json_end_object(w);
    json_key(w, "end");
    json_begin_object(w);
    json_key(w, "line");
    json_add_int(w, end.line);
    json_key(w, "character");
    json_add_int(w, end.character);
    json_end_object(w);
    json_end_object(w);
}

/* Writes, for each file that the check found errors in or read, its URI and the errors as diagnostics. */
static void diagnostics_job(void* argument, Buffer* out) {
    const Document* document = argument;
    Compile         compile  = {0};
    compile_program(document->path, document->text, &compile, NULL);

    JsonWriter w = {0};
    json_begin_array(&w);
    int files = compile.modules.count + 1;
    for (int file = 0; file < files; file++) {
        const char* path = file == 0 ? NULL : compile.modules.items[file - 1];
        if (path != NULL && document->path != NULL && strcmp(path, document->path) == 0) continue;
        json_begin_object(&w);
        json_key(&w, "uri");
        char* uri = path == NULL ? duplicate(document->uri) : uri_of_path(path);
        json_add_text(&w, uri);
        free(uri);
        json_key(&w, "items");
        json_begin_array(&w);
        for (int i = 0; i < compile.count; i++) {
            const FoundError* error = &compile.items[i];
            if (error->in_library) continue;
            bool here = path == NULL ? error->path == NULL || (document->path != NULL && strcmp(error->path, document->path) == 0)
                                     : error->path != NULL && strcmp(error->path, path) == 0;
            if (!here) continue;
            json_begin_object(&w);
            write_range(&w, error->start, error->end);
            json_key(&w, "severity");
            json_add_int(&w, 1);
            json_key(&w, "source");
            json_add_text(&w, "solv");
            json_key(&w, "message");
            json_add_text(&w, error->message);
            json_end_object(&w);
        }
        json_end_array(&w);
        json_end_object(&w);
    }
    json_end_array(&w);
    char* text = json_take(&w);
    buffer_add_string(out, text);
    free(text);
    free_compile(&compile);
}

static Sent* find_sent(const char* uri) {
    for (int i = 0; i < server.sent_count; i++) {
        if (strcmp(server.sent[i].uri, uri) == 0) return &server.sent[i];
    }
    return NULL;
}

/* Sends the errors that any open document has found in the file `uri`, unless they were sent already. */
static void publish(const char* uri) {
    Strings items = {0};
    for (int i = 0; i < server.count; i++) {
        const Document* document = &server.documents[i];
        for (int j = 0; j < document->found_count; j++) {
            if (strcmp(document->found[j].uri, uri) != 0) continue;
            for (int k = 0; k < document->found[j].items.count; k++) {
                const char* item = document->found[j].items.items[k];
                if (!strings_has(&items, item)) strings_add(&items, duplicate(item));
            }
        }
    }
    Buffer list = {0};
    buffer_add_string(&list, "[");
    for (int i = 0; i < items.count; i++) {
        if (i > 0) buffer_add_string(&list, ",");
        buffer_add_string(&list, items.items[i]);
    }
    buffer_add_string(&list, "]");
    strings_free(&items);

    Sent* sent = find_sent(uri);
    if (sent == NULL ? strcmp(list.chars, "[]") == 0 : strcmp(sent->json, list.chars) == 0) {
        free(list.chars);
        return;
    }
    if (sent == NULL) {
        if (server.sent_count == server.sent_capacity) {
            server.sent_capacity = server.sent_capacity < 8 ? 8 : server.sent_capacity * 2;
            server.sent          = realloc(server.sent, sizeof(Sent) * (size_t)server.sent_capacity);
            if (server.sent == NULL) abort();
        }
        sent  = &server.sent[server.sent_count++];
        *sent = (Sent){.uri = duplicate(uri)};
    }
    free(sent->json);
    sent->json = duplicate(list.chars);

    JsonWriter w = {0};
    json_begin_object(&w);
    json_key(&w, "jsonrpc");
    json_add_text(&w, "2.0");
    json_key(&w, "method");
    json_add_text(&w, "textDocument/publishDiagnostics");
    json_key(&w, "params");
    json_begin_object(&w);
    json_key(&w, "uri");
    json_add_text(&w, uri);
    json_key(&w, "diagnostics");
    json_add_raw(&w, list.chars);
    json_end_object(&w);
    json_end_object(&w);
    send(&w);
    free(list.chars);
}

/* Publishes again for every file in `uris`. */
static void publish_all(const Strings* uris) {
    for (int i = 0; i < uris->count; i++) publish(uris->items[i]);
}

static void add_found_uris(Strings* uris, const Document* document) {
    for (int i = 0; i < document->found_count; i++) {
        if (!strings_has(uris, document->found[i].uri)) strings_add(uris, duplicate(document->found[i].uri));
    }
}

static void check_document(Document* document, Strings* uris) {
    add_found_uris(uris, document);
    if (!strings_has(uris, document->uri)) strings_add(uris, duplicate(document->uri));
    if (document->library != NULL) { /* the standard library has no errors to show */
        free_found(document);
        return;
    }
    char  what[64 + PATH_MAX];
    snprintf(what, sizeof what, "the check of %s", document->path != NULL ? path_from_here(document->path) : document->uri);
    char* out = run_job(diagnostics_job, document, what);
    if (out == NULL) return; /* keeps what it found before */
    JsonArena   arena = {0};
    const Json* list  = json_parse(&arena, out, strlen(out)); /* its numbers are read from `out` */
    if (list == NULL || list->type != JSON_ARRAY) {
        json_arena_free(&arena);
        free(out);
        return;
    }
    free_found(document);
    document->found = allocate(sizeof(Found) * (size_t)list->count);
    for (int i = 0; i < list->count; i++) {
        const Json* file  = &list->items[i];
        const Json* items = json_get(file, "items");
        const char* uri   = json_string(json_get(file, "uri"));
        if (uri == NULL || items == NULL || items->type != JSON_ARRAY) continue;
        Found* found = &document->found[document->found_count++];
        *found       = (Found){.uri = duplicate(uri)};
        for (int j = 0; j < items->count; j++) {
            JsonWriter w = {0};
            json_add_value(&w, &items->items[j]);
            strings_add(&found->items, json_take(&w));
        }
    }
    json_arena_free(&arena);
    free(out);
    add_found_uris(uris, document);
}

/* Checks all documents that have changed, or whose modules have, and sends what is new. */
static void check_dirty(void) {
    Strings uris = {0};
    for (int i = 0; i < server.count; i++) {
        Document* document = &server.documents[i];
        if (!document->is_dirty) continue;
        document->is_dirty = false;
        check_document(document, &uris);
    }
    publish_all(&uris);
    strings_free(&uris);
}

/* Marks a document to be checked, and all that use it as a module. */
static void mark_dirty(const char* uri) {
    for (int i = 0; i < server.count; i++) {
        Document* document = &server.documents[i];
        if (strcmp(document->uri, uri) == 0 || has_found(document, uri)) document->is_dirty = true;
    }
}

/* ── Answers that need the types ── */

typedef struct {
    const Document* document;
    Question        question;
    int             offset;     /* in its text */
} Ask;

/* A line made of spaces, with the same length, so that all places after it stay the same. */
static bool blank_line(char* text, int line) {
    char* c = text;
    for (int number = 1; number < line && *c != '\0'; c++) {
        if (*c == '\n') number++;
    }
    bool changed = false;
    for (; *c != '\0' && *c != '\n'; c++) {
        if (*c != ' ' && *c != '\r') {
            *c      = ' ';
            changed = true;
        }
    }
    return changed;
}

static int line_of(const char* text, int offset) {
    int line = 1;
    for (int i = 0; i < offset && text[i] != '\0'; i++) {
        if (text[i] == '\n') line++;
    }
    return line;
}

/* The last line with something on it other than `keep`, or 0. */
static int last_line(const char* text, int keep) {
    int line = 1, last = 0;
    bool any = false;
    for (const char* c = text;; c++) {
        if (*c == '\n' || *c == '\0') {
            if (any && line != keep) last = line;
            if (*c == '\0') break;
            line++;
            any = false;
        } else if (*c != ' ' && *c != '\t' && *c != '\r') {
            any = true;
        }
    }
    return last;
}

/* The last line before `line` with something on it, or 0. */
static int last_line_before(const char* text, int line) {
    int number = 1, last = 0;
    bool any = false;
    for (const char* c = text; number < line; c++) {
        if (*c == '\n' || *c == '\0') {
            if (any) last = number;
            if (*c == '\0') break;
            number++;
            any = false;
        } else if (*c != ' ' && *c != '\t' && *c != '\r') {
            any = true;
        }
    }
    return last;
}

/* What a message at the end of the file expects, as in "}" for "Expect '}' after a block". */
static const char* expected_closer(const char* message) {
    static const char* const closers[] = {"}", ")", "]", ";", NULL};
    const char*              quote     = strchr(message, '\'');
    if (quote == NULL) return NULL;
    for (int i = 0; closers[i] != NULL; i++) {
        size_t length = strlen(closers[i]);
        if (strncmp(quote + 1, closers[i], length) == 0 && quote[1 + length] == '\'') return closers[i];
    }
    return NULL;
}

/* The text of a module that is to be changed: as it was replaced before, as the editor has it, or as it is saved. */
static Replaced* replacement_for(Replacements* replaced, const char* path) {
    for (int i = 0; i < replaced->count; i++) {
        if (strcmp(replaced->items[i].path, path) == 0) return &replaced->items[i];
    }
    const Document* document = document_with_path(path);
    char*           text     = document != NULL ? duplicate(document->text) : read_file(path);
    if (text == NULL) return NULL;
    replaced->items = realloc(replaced->items, sizeof(Replaced) * (size_t)(replaced->count + 1));
    if (replaced->items == NULL) abort();
    replaced->items[replaced->count] = (Replaced){.path = duplicate(path), .text = text};
    return &replaced->items[replaced->count++];
}

static void append(char** text, const char* end) {
    size_t length = strlen(*text);
    char*  longer = allocate(length + strlen(end) + 2);
    memcpy(longer, *text, length);
    longer[length] = '\n';
    strcpy(longer + length + 1, end);
    free(*text);
    *text = longer;
}

/*
 * Compiles the main text again and again, each time without the lines that had
 * errors, until the types are checked. Never blanks the line `keep` of the main text.
 * Returns whether the index got its answer, and leaves `*broken` true if the errors
 * that are left are on that line.
 */
static bool repair(const Ask* ask, char** main_text, Replacements* replaced, Index* index, int keep, int* tries,
                   bool* broken) {
    const char* path = ask->document->path;
    *broken          = false;
    while (*tries > 0) {
        (*tries)--;
        Compile compile = {.replaced = replaced};
        index_free(index);
        if (ask->document->library != NULL) { /* a module of the standard library, which a program uses */
            char module_path[128];
            snprintf(module_path, sizeof module_path, "std.%s", ask->document->library);
            index_init(index, ask->question, module_path, ask->offset, server.in_bytes);
            Buffer source = {0};
            buffer_add_string(&source, "use std.");
            buffer_add_string(&source, ask->document->library);
            buffer_add_string(&source, ";\n");
            compile_program(NULL, source.chars, &compile, index);
            index->path = NULL;
            free(source.chars);
            free_compile(&compile);
            return index->checked;
        }
        index_init(index, ask->question, NULL, ask->offset, server.in_bytes);
        compile_program(path, *main_text, &compile, index);
        if (index->checked) {
            free_compile(&compile);
            return true;
        }
        bool changed = false;
        for (int i = 0; i < compile.count; i++) {
            const FoundError* error = &compile.items[i];
            if (error->in_library) continue;
            bool  in_main = error->path == NULL || (path != NULL && strcmp(error->path, path) == 0);
            char** text   = NULL;
            if (in_main) {
                text = main_text;
            } else {
                Replaced* module = replacement_for(replaced, error->path);
                if (module != NULL) text = &module->text;
            }
            if (text == NULL) continue;
            int line = error->line;
            if (error->at_end) {
                const char* closer = expected_closer(error->message);
                if (closer != NULL && !ends_with(*text, closer)) {
                    append(text, closer);
                    changed = true;
                    continue;
                }
                line = last_line(*text, in_main ? keep : 0);
                if (line == 0) continue;
            }
            if (in_main && line == keep) {
                /* What the line before it left open may be the reason, as with a `use` without a name */
                int before = last_line_before(*text, keep);
                if (before == 0) {
                    *broken = true;
                    continue;
                }
                line = before;
            }
            changed = blank_line(*text, line) || changed;
        }
        free_compile(&compile);
        if (!changed) return false;
    }
    return false;
}

static void free_replacements(Replacements* replaced) {
    for (int i = 0; i < replaced->count; i++) {
        free(replaced->items[i].path);
        free(replaced->items[i].text);
    }
    free(replaced->items);
    *replaced = (Replacements){0};
}

static void write_position(JsonWriter* w, const char* key, Position position) {
    json_key(w, key);
    json_begin_object(w);
    json_key(w, "line");
    json_add_int(w, position.line);
    json_key(w, "character");
    json_add_int(w, position.character);
    json_end_object(w);
}

/* For a hover or a definition: the answer, as JSON. */
static void name_job(void* argument, Buffer* out) {
    const Ask*   ask      = argument;
    char*        text     = duplicate(ask->document->text);
    Replacements replaced = {0};
    Index        index;
    index_init(&index, ask->question, NULL, ask->offset, server.in_bytes);
    int  tries = 30;
    bool broken;
    repair(ask, &text, &replaced, &index, 0, &tries, &broken);

    JsonWriter w = {0};
    if (ask->question == ASK_HOVER && index.hover != NULL) {
        json_begin_object(&w);
        json_key(&w, "contents");
        json_begin_object(&w);
        json_key(&w, "kind");
        json_add_text(&w, "markdown");
        json_key(&w, "value");
        json_add_text(&w, index.hover);
        json_end_object(&w);
        json_end_object(&w);
    } else if (ask->question == ASK_DEFINITION && index.has_target) {
        char* uri;
        if (index.target_path == NULL)       uri = duplicate(ask->document->uri);
        else if (index.target_in_library)    uri = library_uri(index.target_path);
        else {
            char* full = full_path(index.target_path);
            uri        = uri_of_path(full);
            free(full);
        }
        if (uri != NULL) {
            json_begin_object(&w);
            json_key(&w, "uri");
            json_add_text(&w, uri);
            json_key(&w, "range");
            json_begin_object(&w);
            write_position(&w, "start", index.target_start);
            write_position(&w, "end", index.target_end);
            json_end_object(&w);
            json_end_object(&w);
            free(uri);
        }
    }
    char* answer = json_take(&w);
    buffer_add_string(out, answer[0] != '\0' ? answer : "null");
    free(answer);
    index_free(&index);
    free_replacements(&replaced);
    free(text);
}

/* ── Completion ── */

static bool is_name_character(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

static void write_item(JsonWriter* w, const char* label, ItemKind kind, const char* detail) {
    json_begin_object(w);
    json_key(w, "label");
    json_add_text(w, label);
    json_key(w, "kind");
    json_add_int(w, kind);
    if (detail != NULL) {
        json_key(w, "detail");
        json_add_text(w, detail);
    }
    json_end_object(w);
}

static void write_keywords(JsonWriter* w, const Index* index) {
    for (int i = 0; keywords[i] != NULL; i++) {
        bool taken = false;
        for (int j = 0; index != NULL && j < index->item_count; j++) taken = taken || strcmp(index->items[j].label, keywords[i]) == 0;
        if (!taken) write_item(w, keywords[i], ITEM_KEYWORD, NULL);
    }
}

/* The modules that `use` can name after `prefix`, as in "games." for the folder games. */
static void write_module_names(JsonWriter* w, const Document* document, const char* prefix) {
    if (strcmp(prefix, "std.") == 0) {
        for (int i = 0; library_module(i) != NULL; i++) write_item(w, library_module(i), ITEM_MODULE, "module of the standard library");
        return;
    }
    if (starts_with(prefix, "std.")) return;
    Buffer folder = {0};
    if (document->path != NULL) {
        const char* slash = strrchr(document->path, '/');
        buffer_add(&folder, document->path, (size_t)(slash - document->path) + 1);
    } else {
        buffer_add_string(&folder, "./");
    }
    for (const char* c = prefix; *c != '\0'; c++) buffer_add(&folder, *c == '.' ? "/" : c, 1);
    if (prefix[0] == '\0') write_item(w, "std", ITEM_MODULE, "the standard library");
    Strings modules = {0}, folders = {0};
    DIR*    dir     = opendir(folder.chars);
    if (dir != NULL) {
        struct dirent* entry;
        while ((entry = readdir(dir)) != NULL) {
            const char* name = entry->d_name;
            Buffer      path = {0};
            buffer_add_string(&path, folder.chars);
            buffer_add_string(&path, name);
            struct stat info;
            bool        is_folder = stat(path.chars, &info) == 0 && S_ISDIR(info.st_mode);
            bool        is_file   = !is_folder && ends_with(name, ".slv");
            size_t      length    = strlen(name) - (is_file ? strlen(".slv") : 0);
            bool        plain     = length > 0 && !(name[0] >= '0' && name[0] <= '9');
            for (size_t i = 0; i < length; i++) plain = plain && is_name_character(name[i]);
            /* not the file itself */
            if (is_file && document->path != NULL && strcmp(path.chars, document->path) == 0) plain = false;
            free(path.chars);
            if (plain && (is_folder || is_file)) strings_add(is_folder ? &folders : &modules, copy_of(name, length));
        }
        closedir(dir);
    }
    if (modules.count > 0) qsort(modules.items, (size_t)modules.count, sizeof(char*), compare_strings);
    if (folders.count > 0) qsort(folders.items, (size_t)folders.count, sizeof(char*), compare_strings);
    for (int i = 0; i < modules.count; i++) write_item(w, modules.items[i], ITEM_MODULE, "module");
    for (int i = 0; i < folders.count; i++) write_item(w, folders.items[i], ITEM_MODULE, "folder");
    strings_free(&modules);
    strings_free(&folders);
    free(folder.chars);
}

/* What comes before the name at the cursor on its line, which decides what can come there. */
typedef enum { COMPLETE_NOTHING, COMPLETE_CHECKED, COMPLETE_USE } CompletionKind;

static CompletionKind completion_kind(const char* text, int start, char** use_prefix) {
    int line_start = start;
    while (line_start > 0 && text[line_start - 1] != '\n') line_start--;
    /* Not in a string or a comment */
    bool in_string = false;
    for (int i = line_start; i < start; i++) {
        if (in_string) {
            if (text[i] == '\\' && i + 1 < start) i++;
            else if (text[i] == '"') in_string = false;
        } else if (text[i] == '"') {
            in_string = true;
        } else if (text[i] == '/' && text[i + 1] == '/') {
            return COMPLETE_NOTHING;
        }
    }
    if (in_string) return COMPLETE_NOTHING;
    if (start < (int)strlen(text) && text[start] >= '0' && text[start] <= '9') return COMPLETE_NOTHING;
    if (start > 0 && text[start - 1] >= '0' && text[start - 1] <= '9') {
        int i = start - 1;
        while (i > line_start && is_name_character(text[i - 1])) i--;
        if (text[i] >= '0' && text[i] <= '9') return COMPLETE_NOTHING;
    }

    /* After `use`, a path of modules */
    int i = line_start;
    while (text[i] == ' ' || text[i] == '\t') i++;
    int words = i;
    if (strncmp(text + i, "pub", 3) == 0 && (text[i + 3] == ' ' || text[i + 3] == '\t')) {
        i += 3;
        while (text[i] == ' ' || text[i] == '\t') i++;
    }
    if (strncmp(text + i, "use", 3) == 0 && (text[i + 3] == ' ' || text[i + 3] == '\t')) {
        i += 3;
        while (text[i] == ' ' || text[i] == '\t') i++;
        int path_start = i;
        while (i < start && (is_name_character(text[i]) || text[i] == '.')) i++;
        if (i == start) {
            *use_prefix = copy_of(text + path_start, (size_t)(start - path_start));
            return COMPLETE_USE;
        }
    }
    (void)words;

    /* Where a new name is given */
    int before = start;
    while (before > line_start && (text[before - 1] == ' ' || text[before - 1] == '\t')) before--;
    int word_start = before;
    while (word_start > line_start && is_name_character(text[word_start - 1])) word_start--;
    static const char* const naming[] = {"def", "struct", "enum", "for", "as", NULL};
    if (before < start) {
        for (int k = 0; naming[k] != NULL; k++) {
            size_t length = strlen(naming[k]);
            if ((size_t)(before - word_start) == length && strncmp(text + word_start, naming[k], length) == 0) return COMPLETE_NOTHING;
        }
    }
    return COMPLETE_CHECKED;
}

typedef struct {
    const Document* document;
    int             offset;
} CompleteAsk;

/* The text with the line `line` (from 1) replaced. */
static char* with_line(const char* text, int line, const char* new_line) {
    const char* start = text;
    for (int number = 1; number < line && *start != '\0'; start++) {
        if (*start == '\n') number++;
    }
    const char* end = start + strcspn(start, "\n");
    Buffer      out = {0};
    buffer_add(&out, text, (size_t)(start - text));
    buffer_add_string(&out, new_line);
    buffer_add_string(&out, end);
    return out.chars;
}

static void completion_job(void* argument, Buffer* out) {
    const CompleteAsk* complete = argument;
    const Document*     document = complete->document;
    const char*         text     = document->text;
    int                 length   = (int)strlen(text);
    int                 at       = complete->offset > length ? length : complete->offset;
    /* Never below 0, as neither is, see index_offset(). But gcc can't tell, and warns that `start`
       could make a size of 2^64 - 1 for buffer_add() below. */
    if (at < 0) at = 0;
    int                 start    = at;
    while (start > 0 && is_name_character(text[start - 1])) start--;
    int end = at;
    while (end < length && is_name_character(text[end])) end++;

    JsonWriter w = {0};
    json_begin_object(&w);
    json_key(&w, "isIncomplete");
    json_add_bool(&w, false);
    json_key(&w, "items");
    json_begin_array(&w);

    char*           use_prefix = NULL;
    CompletionKind kind       = document->library != NULL ? COMPLETE_NOTHING : completion_kind(text, start, &use_prefix);
    if (kind == COMPLETE_USE) {
        write_module_names(&w, document, use_prefix);
        free(use_prefix);
    } else if (kind == COMPLETE_CHECKED) {
        /* The text with the sentinel in place of the name at the cursor */
        Buffer changed = {0};
        buffer_add(&changed, text, (size_t)start);
        buffer_add_string(&changed, SENTINEL);
        buffer_add_string(&changed, text + end);
        int line = line_of(changed.chars, start);
        int line_start = start;
        while (line_start > 0 && changed.chars[line_start - 1] != '\n') line_start--;
        int after = start + SENTINEL_LENGTH;

        /* What the line can be, from what it is to less of it */
        static const char* const endings[] = {"", ";", ")", ");", "))", "));", ")))", "]", "];", ")]", " => nil,", " => nil",
                                              " { }", "}", ")}", "};", NULL};
        Strings lines = {0};
        strings_add(&lines, NULL); /* as it is */
        for (int i = 0; endings[i] != NULL; i++) {
            Buffer candidate = {0};
            buffer_add(&candidate, changed.chars + line_start, (size_t)(after - line_start));
            buffer_add_string(&candidate, endings[i]);
            strings_add(&lines, candidate.chars);
        }
        {   /* only what comes before the dot, as a statement */
            int indent_end = line_start;
            while (changed.chars[indent_end] == ' ' || changed.chars[indent_end] == '\t') indent_end++;
            int chain = start;
            while (chain > line_start && (is_name_character(changed.chars[chain - 1]) || changed.chars[chain - 1] == '.')) chain--;
            Buffer candidate = {0};
            buffer_add(&candidate, changed.chars + line_start, (size_t)(indent_end - line_start));
            buffer_add(&candidate, changed.chars + chain, (size_t)(after - chain));
            buffer_add_string(&candidate, ";");
            strings_add(&lines, candidate.chars);
        }

        Index index;
        index_init(&index, ASK_COMPLETION, NULL, start, server.in_bytes);
        Ask  ask   = {.document = document, .question = ASK_COMPLETION, .offset = start};
        int  tries = 60;
        bool found = false;
        for (int i = 0; i < lines.count && !found && tries > 0; i++) {
            char* candidate = lines.items[i] == NULL ? duplicate(changed.chars) : with_line(changed.chars, line, lines.items[i]);
            Replacements replaced = {0};
            bool         broken;
            repair(&ask, &candidate, &replaced, &index, line, &tries, &broken);
            found = index.snapshot != NULL;
            free_replacements(&replaced);
            free(candidate);
        }
        if (found) {
            for (int i = 0; i < index.item_count; i++) {
                const Item* item = &index.items[i];
                if (strcmp(item->label, SENTINEL) == 0) continue;
                write_item(&w, item->label, item->kind, item->detail);
            }
            if (index.place == PLACE_NAME) write_keywords(&w, &index);
        } else {
            write_keywords(&w, NULL);
        }
        index_free(&index);
        for (int i = 0; i < lines.count; i++) free(lines.items[i]);
        free(lines.items);
        free(changed.chars);
    }
    json_end_array(&w);
    json_end_object(&w);
    char* answer = json_take(&w);
    buffer_add_string(out, answer);
    free(answer);
}

/* ── Messages ── */

/* The document and the place in it that the parameters of a request are about, or NULL. */
static Document* place_of(const Json* params, int* offset) {
    const char* uri      = json_string(json_get(json_get(params, "textDocument"), "uri"));
    const Json* position = json_get(params, "position");
    Position    place;
    if (uri == NULL || !json_int(json_get(position, "line"), &place.line) ||
        !json_int(json_get(position, "character"), &place.character) || place.line < 0 || place.character < 0)
        return NULL;
    Document* document = find_document(uri);
    if (document == NULL) return NULL;
    *offset = index_offset(document->text, place, server.in_bytes);
    return document;
}

static void answer_name(const Json* id, const Json* params, Question question, const char* what) {
    int       offset;
    Document* document = place_of(params, &offset);
    if (document == NULL) {
        bool valid = json_string(json_get(json_get(params, "textDocument"), "uri")) != NULL;
        if (valid) send_result(id, "null");
        else       send_error(id, INVALID_PARAMS, "Expect a textDocument and a position");
        return;
    }
    Ask   ask = {.document = document, .question = question, .offset = offset};
    char* out = run_job(name_job, &ask, what);
    send_result(id, out != NULL && out[0] != '\0' ? out : "null");
    free(out);
}

static void answer_completion(const Json* id, const Json* params) {
    int       offset;
    Document* document = place_of(params, &offset);
    if (document == NULL) {
        bool valid = json_string(json_get(json_get(params, "textDocument"), "uri")) != NULL;
        if (valid) send_result(id, "null");
        else       send_error(id, INVALID_PARAMS, "Expect a textDocument and a position");
        return;
    }
    CompleteAsk ask = {.document = document, .offset = offset};
    char*        out = run_job(completion_job, &ask, "a completion");
    send_result(id, out != NULL && out[0] != '\0' ? out : "null");
    free(out);
}

static void answer_initialize(const Json* id, const Json* params) {
    const Json* encodings = json_get(json_get(json_get(params, "capabilities"), "general"), "positionEncodings");
    server.in_bytes       = false;
    for (int i = 0; encodings != NULL && encodings->type == JSON_ARRAY && i < encodings->count; i++) {
        const char* encoding = json_string(&encodings->items[i]);
        if (encoding != NULL && strcmp(encoding, "utf-8") == 0) server.in_bytes = true;
    }
    /* The folder of the project, which paths in messages start at, as for `solv check` run there */
    const char* root_uri = json_string(json_get(params, "rootUri"));
    char*       root     = root_uri != NULL ? path_of_uri(root_uri) : NULL;
    if (root == NULL && json_string(json_get(params, "rootPath")) != NULL) root = duplicate(json_string(json_get(params, "rootPath")));
    if (root != NULL) {
        if (chdir(root) != 0) say("could not go to %s", root);
        else                  say("working in %s", root);
        free(root);
    }
    write_library();
    server.initialized = true;

    JsonWriter w = {0};
    json_begin_object(&w);
    json_key(&w, "capabilities");
    json_begin_object(&w);
    json_key(&w, "positionEncoding");
    json_add_text(&w, server.in_bytes ? "utf-8" : "utf-16");
    json_key(&w, "textDocumentSync");
    json_begin_object(&w);
    json_key(&w, "openClose");
    json_add_bool(&w, true);
    json_key(&w, "change");
    json_add_int(&w, 1);
    json_key(&w, "save");
    json_begin_object(&w);
    json_key(&w, "includeText");
    json_add_bool(&w, false);
    json_end_object(&w);
    json_end_object(&w);
    json_key(&w, "completionProvider");
    json_begin_object(&w);
    json_key(&w, "triggerCharacters");
    json_begin_array(&w);
    json_add_text(&w, ".");
    json_end_array(&w);
    json_end_object(&w);
    json_key(&w, "hoverProvider");
    json_add_bool(&w, true);
    json_key(&w, "definitionProvider");
    json_add_bool(&w, true);
    json_end_object(&w);
    json_key(&w, "serverInfo");
    json_begin_object(&w);
    json_key(&w, "name");
    json_add_text(&w, "solv");
    json_end_object(&w);
    json_end_object(&w);
    char* result = json_take(&w);
    send_result(id, result);
    free(result);
}

static void open_document(const Json* params) {
    const Json* item = json_get(params, "textDocument");
    const char* uri  = json_string(json_get(item, "uri"));
    const Json* text = json_get(item, "text");
    if (uri == NULL || json_string(text) == NULL) {
        say("didOpen without a uri and a text");
        return;
    }
    Document* document = find_document(uri);
    if (document == NULL) {
        if (server.count == server.capacity) {
            server.capacity  = server.capacity < 8 ? 8 : server.capacity * 2;
            server.documents = realloc(server.documents, sizeof(Document) * (size_t)server.capacity);
            if (server.documents == NULL) abort();
        }
        document  = &server.documents[server.count++];
        *document = (Document){.uri = duplicate(uri)};
        char* path = path_of_uri(uri);
        if (path != NULL) {
            document->path = full_path(path);
            free(path);
            document->library = library_name_of(document->path);
        }
    }
    free(document->text);
    document->text = duplicate(text->string); /* up to a '\0', as for programs */
    mark_dirty(uri);
}

/* Puts `new_text` in place of what is between two positions. */
static void change_range(Document* document, const Json* range, const char* new_text) {
    Position start, end;
    const Json* from = json_get(range, "start");
    const Json* to   = json_get(range, "end");
    if (!json_int(json_get(from, "line"), &start.line) || !json_int(json_get(from, "character"), &start.character) ||
        !json_int(json_get(to, "line"), &end.line) || !json_int(json_get(to, "character"), &end.character) ||
        start.line < 0 || start.character < 0 || end.line < 0 || end.character < 0) {
        say("a change with a range that can't be read");
        return;
    }
    int first = index_offset(document->text, start, server.in_bytes);
    int last  = index_offset(document->text, end, server.in_bytes);
    if (last < first) last = first;
    Buffer changed = {0};
    buffer_add(&changed, document->text, (size_t)first);
    buffer_add_string(&changed, new_text);
    buffer_add_string(&changed, document->text + last);
    free(document->text);
    document->text = changed.chars;
}

static void change_document(const Json* params) {
    const char* uri      = json_string(json_get(json_get(params, "textDocument"), "uri"));
    const Json* changes  = json_get(params, "contentChanges");
    Document*   document = uri != NULL ? find_document(uri) : NULL;
    if (document == NULL || changes == NULL || changes->type != JSON_ARRAY) {
        say("didChange for a document that isn't open, or without changes");
        return;
    }
    for (int i = 0; i < changes->count; i++) {
        const char* text  = json_string(json_get(&changes->items[i], "text"));
        const Json* range = json_get(&changes->items[i], "range");
        if (text == NULL) continue;
        if (range != NULL && range->type == JSON_OBJECT) {
            change_range(document, range, text);
        } else {
            free(document->text);
            document->text = duplicate(text);
        }
    }
    mark_dirty(uri);
}

static void close_document(const Json* params) {
    const char* uri      = json_string(json_get(json_get(params, "textDocument"), "uri"));
    Document*   document = uri != NULL ? find_document(uri) : NULL;
    if (document == NULL) return;
    Strings uris = {0};
    add_found_uris(&uris, document);
    if (!strings_has(&uris, uri)) strings_add(&uris, duplicate(uri));
    char* closed = duplicate(uri);
    free_found(document);
    free(document->uri);
    free(document->path);
    free(document->text);
    free(document->library);
    *document = server.documents[--server.count];
    mark_dirty(closed); /* those that use it read it from its file now */
    free(closed);
    publish_all(&uris);
    strings_free(&uris);
}

static void save_document(void) {
    for (int i = 0; i < server.count; i++) server.documents[i].is_dirty = true;
}

static bool is_notification(const char* method) {
    static const char* const notifications[] = {"initialized", "textDocument/didOpen", "textDocument/didChange",
                                                "textDocument/didClose", "textDocument/didSave", NULL};
    for (int i = 0; notifications[i] != NULL; i++) {
        if (strcmp(method, notifications[i]) == 0) return true;
    }
    return false;
}

/* Handles one message. Returns false after `exit`. */
static bool handle(const char* body, size_t length, int* exit_code) {
    JsonArena   arena   = {0};
    const Json* message = json_parse(&arena, body, length);
    if (message == NULL) {
        say("a message that isn't JSON");
        send_error(NULL, PARSE_ERROR, "The message isn't JSON");
        json_arena_free(&arena);
        return true;
    }
    const Json* id     = json_get(message, "id");
    const char* method = json_string(json_get(message, "method"));
    const Json* params = json_get(message, "params");
    bool        valid_id = id == NULL || id->type == JSON_NUMBER || id->type == JSON_STRING;
    if (message->type != JSON_OBJECT || !valid_id || (method == NULL && id == NULL)) {
        say("a message that isn't a request, a notification or a response");
        send_error(valid_id ? id : NULL, INVALID_REQUEST, "Expect a request or a notification");
        json_arena_free(&arena);
        return true;
    }
    if (method == NULL) { /* a response to the server, which asks nothing */
        json_arena_free(&arena);
        return true;
    }
    say("got %s", method);
    bool is_request = id != NULL;
    if (is_request && server.initialized) check_dirty(); /* so that the errors come first, as the editor would see them */

    if (strcmp(method, "exit") == 0) {
        *exit_code = server.shut_down ? 0 : 1;
        json_arena_free(&arena);
        return false;
    }
    if (is_request && server.shut_down) {
        send_error(id, INVALID_REQUEST, "The server is shut down");
    } else if (strcmp(method, "initialize") == 0) {
        if (!is_request) {
            /* nothing to answer */
        } else if (server.initialized) {
            send_error(id, INVALID_REQUEST, "The server is initialized already");
        } else if (params != NULL && params->type != JSON_OBJECT) {
            send_error(id, INVALID_PARAMS, "Expect an object as params");
        } else {
            answer_initialize(id, params);
        }
    } else if (!server.initialized) {
        if (is_request) send_error(id, SERVER_NOT_INITIALIZED, "The server isn't initialized yet");
    } else if (strcmp(method, "shutdown") == 0) {
        if (is_request) {
            server.shut_down = true;
            send_result(id, "null");
        }
    } else if (is_request && is_notification(method)) {
        send_error(id, INVALID_REQUEST, "This is a notification, which has no id");
    } else if (strcmp(method, "textDocument/didOpen") == 0) {
        open_document(params);
    } else if (strcmp(method, "textDocument/didChange") == 0) {
        change_document(params);
    } else if (strcmp(method, "textDocument/didClose") == 0) {
        close_document(params);
    } else if (strcmp(method, "textDocument/didSave") == 0) {
        save_document();
    } else if (strcmp(method, "textDocument/hover") == 0 && is_request) {
        answer_name(id, params, ASK_HOVER, "a hover");
    } else if (strcmp(method, "textDocument/definition") == 0 && is_request) {
        answer_name(id, params, ASK_DEFINITION, "a definition");
    } else if (strcmp(method, "textDocument/completion") == 0 && is_request) {
        answer_completion(id, params);
    } else if (is_request) {
        send_error(id, METHOD_NOT_FOUND, "The server doesn't support this method");
    }
    json_arena_free(&arena);
    return true;
}

static void free_server(void) {
    while (server.count > 0) {
        Document* document = &server.documents[--server.count];
        free_found(document);
        free(document->uri);
        free(document->path);
        free(document->text);
        free(document->library);
    }
    free(server.documents);
    for (int i = 0; i < server.sent_count; i++) {
        free(server.sent[i].uri);
        free(server.sent[i].json);
    }
    free(server.sent);
    free(library_folder);
    library_folder = NULL;
    server         = (Server){0};
}

int lsp_main(const char* log_path) {
    if (log_path != NULL) {
        log_file = fopen(log_path, "a");
        if (log_file == NULL) {
            fprintf(stderr, "solv lsp: could not open the log %s\n", log_path);
            return 74;
        }
    }
    signal(SIGPIPE, SIG_IGN);
    say("started");
    int exit_code = 1;
    while (true) {
        size_t length;
        char*  body = read_message(&length);
        if (body == NULL) {
            say("the input has ended");
            break;
        }
        bool going = handle(body, length, &exit_code);
        free(body);
        if (!going) break;
        if (!has_input()) check_dirty();
    }
    say("stopped with exit code %d", exit_code);
    free_server();
    if (log_file != NULL) fclose(log_file);
    return exit_code;
}
