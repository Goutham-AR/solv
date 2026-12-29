#define _POSIX_C_SOURCE 200809L /* for clock_gettime() and strdup() */
#define CURL_DISABLE_TYPECHECK
#define CURL_DISABLE_DEPRECATION
#define CURL_NO_OLDIES
#include "client.h"
#include <curl/curl.h>
#include <dlfcn.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/*
 * libcurl, loaded with dlopen() on the first request, and its multi interface driven by the
 * tasks: libcurl says which sockets it waits for in socket_changed(), and when it needs a
 * turn in timer_changed(). Nothing here waits.
 */

/* How many redirects are followed. */
#define REDIRECTS_MAX 10

/* ── libcurl ── */

typedef struct {
    CURLcode (*global_init)(long flags);
    CURLM*   (*multi_init)(void);
    CURLMcode (*multi_setopt)(CURLM* multi, CURLMoption option, ...);
    CURLMcode (*multi_add_handle)(CURLM* multi, CURL* easy);
    CURLMcode (*multi_remove_handle)(CURLM* multi, CURL* easy);
    CURLMcode (*multi_socket_action)(CURLM* multi, curl_socket_t socket, int mask, int* running);
    CURLMsg*  (*multi_info_read)(CURLM* multi, int* left);
    CURLMcode (*multi_cleanup)(CURLM* multi);
    CURL*     (*easy_init)(void);
    CURLcode  (*easy_setopt)(CURL* easy, CURLoption option, ...);
    CURLcode  (*easy_getinfo)(CURL* easy, CURLINFO info, ...);
    void      (*easy_cleanup)(CURL* easy);
    const char* (*easy_strerror)(CURLcode code);
    struct curl_slist* (*slist_append)(struct curl_slist* list, const char* text);
    void      (*slist_free_all)(struct curl_slist* list);
} Curl;

static Curl curl;
static bool curl_loaded;

/* Where libcurl can be. CMake gives the one it found, as SOLV_CURL_PATH. */
static const char* const library_names[] = {
#ifdef SOLV_CURL_PATH
    SOLV_CURL_PATH,
#endif
#ifdef __APPLE__
    "/usr/lib/libcurl.4.dylib", "libcurl.4.dylib", "/opt/homebrew/opt/curl/lib/libcurl.4.dylib",
    "/usr/local/opt/curl/lib/libcurl.4.dylib",
#else
    "libcurl.so.4", "libcurl-gnutls.so.4", "libcurl.so",
#endif
    NULL,
};

static bool load_curl(char* error, size_t size) {
    if (curl_loaded) return true;
    void* library = NULL;
    for (int i = 0; library_names[i] != NULL && library == NULL; i++) library = dlopen(library_names[i], RTLD_NOW | RTLD_LOCAL);
    if (library == NULL) {
        snprintf(error, size, "libcurl isn't installed, which std.http needs for requests (see the README of solv)");
        return false;
    }
    /* A function pointer from dlsym(), as POSIX allows */
#define LOAD(field, name)                                                                      \
    do {                                                                                       \
        void* found = dlsym(library, name);                                                    \
        if (found == NULL) {                                                                   \
            snprintf(error, size, "the libcurl that was found has no %s, so it is too old", name); \
            return false;                                                                      \
        }                                                                                      \
        memcpy(&curl.field, &found, sizeof found);                                             \
    } while (false)
    LOAD(global_init, "curl_global_init");
    LOAD(multi_init, "curl_multi_init");
    LOAD(multi_setopt, "curl_multi_setopt");
    LOAD(multi_add_handle, "curl_multi_add_handle");
    LOAD(multi_remove_handle, "curl_multi_remove_handle");
    LOAD(multi_socket_action, "curl_multi_socket_action");
    LOAD(multi_info_read, "curl_multi_info_read");
    LOAD(multi_cleanup, "curl_multi_cleanup");
    LOAD(easy_init, "curl_easy_init");
    LOAD(easy_setopt, "curl_easy_setopt");
    LOAD(easy_getinfo, "curl_easy_getinfo");
    LOAD(easy_cleanup, "curl_easy_cleanup");
    LOAD(easy_strerror, "curl_easy_strerror");
    LOAD(slist_append, "curl_slist_append");
    LOAD(slist_free_all, "curl_slist_free_all");
#undef LOAD
    if (curl.global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        snprintf(error, size, "libcurl could not start");
        return false;
    }
    curl_loaded = true; /* it stays loaded until the program ends */
    return true;
}

/* ── Text that grows ── */

typedef struct {
    char*  chars;
    size_t length;
    size_t capacity;
    bool   failed; /* no memory */
} Text;

static void text_add(Text* text, const char* chars, size_t length) {
    if (text->failed) return;
    if (text->length + length + 1 > text->capacity) {
        size_t capacity = text->capacity < 256 ? 256 : text->capacity;
        while (capacity < text->length + length + 1) capacity *= 2;
        char* grown = realloc(text->chars, capacity);
        if (grown == NULL) {
            text->failed = true;
            return;
        }
        text->chars    = grown;
        text->capacity = capacity;
    }
    memcpy(text->chars + text->length, chars, length);
    text->length += length;
    text->chars[text->length] = '\0';
}

/* ── Requests ── */

typedef struct Transfer {
    CURL*              easy;
    void*              owner;
    char*              url;
    double             timeout;
    struct curl_slist* headers;
    Text               body;
    Text               header_lines;
    char               error[CURL_ERROR_SIZE];
    struct Transfer*   next;
} Transfer;

typedef struct {
    curl_socket_t fd;
    int           what; /* CURL_POLL_IN, CURL_POLL_OUT or CURL_POLL_INOUT */
} Socket;

struct Client {
    CURLM*    multi;
    Transfer* transfers; /* that are going on */
    int       running;
    Socket*   sockets;
    int       socket_count;
    int       socket_capacity;
    double    wakes_at; /* when libcurl needs a turn, or below 0 for never */
};

static double now(void) {
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return (double)time.tv_sec + (double)time.tv_nsec / 1e9;
}

static int socket_changed(CURL* easy, curl_socket_t fd, int what, void* owner, void* socket_owner) {
    (void)easy;
    (void)socket_owner;
    Client* client = owner;
    for (int i = 0; i < client->socket_count; i++) {
        if (client->sockets[i].fd != fd) continue;
        if (what == CURL_POLL_REMOVE) client->sockets[i] = client->sockets[--client->socket_count];
        else                          client->sockets[i].what = what;
        return 0;
    }
    if (what == CURL_POLL_REMOVE) return 0;
    if (client->socket_count == client->socket_capacity) {
        int     capacity = client->socket_capacity < 8 ? 8 : client->socket_capacity * 2;
        Socket* grown    = realloc(client->sockets, sizeof(Socket) * (size_t)capacity);
        if (grown == NULL) return -1;
        client->sockets         = grown;
        client->socket_capacity = capacity;
    }
    client->sockets[client->socket_count++] = (Socket){.fd = fd, .what = what};
    return 0;
}

static int timer_changed(CURLM* multi, long milliseconds, void* owner) {
    (void)multi;
    Client* client   = owner;
    client->wakes_at = milliseconds < 0 ? -1 : now() + (double)milliseconds / 1000;
    return 0;
}

Client* client_new(char* error, size_t size) {
    if (!load_curl(error, size)) return NULL;
    Client* client = calloc(1, sizeof(Client));
    if (client == NULL) {
        snprintf(error, size, "no memory left");
        return NULL;
    }
    client->multi = curl.multi_init();
    if (client->multi == NULL) {
        free(client);
        snprintf(error, size, "libcurl could not start");
        return NULL;
    }
    client->wakes_at = -1;
    curl.multi_setopt(client->multi, CURLMOPT_SOCKETFUNCTION, socket_changed);
    curl.multi_setopt(client->multi, CURLMOPT_SOCKETDATA, client);
    curl.multi_setopt(client->multi, CURLMOPT_TIMERFUNCTION, timer_changed);
    curl.multi_setopt(client->multi, CURLMOPT_TIMERDATA, client);
    return client;
}

static void free_transfer(Client* client, Transfer* transfer) {
    curl.multi_remove_handle(client->multi, transfer->easy);
    curl.easy_cleanup(transfer->easy);
    curl.slist_free_all(transfer->headers);
    free(transfer->url);
    free(transfer->body.chars);
    free(transfer->header_lines.chars);
    free(transfer);
}

void client_free(Client* client) {
    if (client == NULL) return;
    while (client->transfers != NULL) {
        Transfer* transfer = client->transfers;
        client->transfers  = transfer->next;
        free_transfer(client, transfer);
    }
    curl.multi_cleanup(client->multi);
    free(client->sockets);
    free(client);
}

static size_t take_body(char* chars, size_t size, size_t count, void* owner) {
    Transfer* transfer = owner;
    text_add(&transfer->body, chars, size * count);
    return transfer->body.failed ? 0 : size * count;
}

/* Each line of the headers, also of the answers before a redirect, which a new status line starts. */
static size_t take_header(char* chars, size_t size, size_t count, void* owner) {
    Transfer* transfer = owner;
    size_t    length   = size * count;
    if (length >= 5 && memcmp(chars, "HTTP/", 5) == 0) transfer->header_lines.length = 0;
    else if (!(length <= 2 && (chars[0] == '\r' || chars[0] == '\n'))) text_add(&transfer->header_lines, chars, length);
    return transfer->header_lines.failed ? 0 : length;
}

static bool starts_with_word(const char* text, const char* word) {
    size_t length = strlen(word);
    for (size_t i = 0; i < length; i++) {
        char c = text[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != word[i]) return false;
    }
    return true;
}

/* Whether one of the headers has this name. */
static bool has_header(const ClientRequest* request, const char* name) {
    size_t length = strlen(name);
    for (int i = 0; i < request->header_count; i++) {
        if (starts_with_word(request->headers[i], name) && request->headers[i][length] == ':') return true;
    }
    return false;
}

bool client_start(Client* client, const ClientRequest* request, void* owner, char* error, size_t size) {
    if (!starts_with_word(request->url, "http://") && !starts_with_word(request->url, "https://")) {
        snprintf(error, size, "can't fetch %s: only URLs that start with http:// or https:// work", request->url);
        return false;
    }
    Transfer* transfer = calloc(1, sizeof(Transfer));
    if (transfer == NULL || (transfer->easy = curl.easy_init()) == NULL || (transfer->url = strdup(request->url)) == NULL) {
        if (transfer != NULL && transfer->easy != NULL) curl.easy_cleanup(transfer->easy);
        free(transfer);
        snprintf(error, size, "no memory left for a request to %s", request->url);
        return false;
    }
    transfer->owner   = owner;
    transfer->timeout = request->timeout;
    CURL* easy        = transfer->easy;
    curl.easy_setopt(easy, CURLOPT_URL, request->url);
    curl.easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
    curl.easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 1L);
    curl.easy_setopt(easy, CURLOPT_MAXREDIRS, (long)REDIRECTS_MAX);
    curl.easy_setopt(easy, CURLOPT_ACCEPT_ENCODING, ""); /* what it can unpack, which it does */
    curl.easy_setopt(easy, CURLOPT_USERAGENT, "solv");
    curl.easy_setopt(easy, CURLOPT_ERRORBUFFER, transfer->error);
    curl.easy_setopt(easy, CURLOPT_WRITEFUNCTION, take_body);
    curl.easy_setopt(easy, CURLOPT_WRITEDATA, transfer);
    curl.easy_setopt(easy, CURLOPT_HEADERFUNCTION, take_header);
    curl.easy_setopt(easy, CURLOPT_HEADERDATA, transfer);
    curl.easy_setopt(easy, CURLOPT_PRIVATE, transfer);
    /* Only HTTP, also after a redirect. The _STR ones are from libcurl 7.85 on. */
    if (curl.easy_setopt(easy, CURLOPT_PROTOCOLS_STR, "http,https") != CURLE_OK)
        curl.easy_setopt(easy, (CURLoption)181 /* CURLOPT_PROTOCOLS */, (long)(CURLPROTO_HTTP | CURLPROTO_HTTPS));
    if (curl.easy_setopt(easy, CURLOPT_REDIR_PROTOCOLS_STR, "http,https") != CURLE_OK)
        curl.easy_setopt(easy, (CURLoption)182 /* CURLOPT_REDIR_PROTOCOLS */, (long)(CURLPROTO_HTTP | CURLPROTO_HTTPS));
    if (request->timeout > 0) {
        double milliseconds = request->timeout * 1000;
        curl.easy_setopt(easy, CURLOPT_TIMEOUT_MS, milliseconds < 1 ? 1L : milliseconds > 1e15 ? 0L : (long)milliseconds);
    }

    const char* method = request->method;
    bool        sends  = request->body_length > 0 || strcmp(method, "POST") == 0 || strcmp(method, "PUT") == 0 ||
                         strcmp(method, "PATCH") == 0;
    if (strcmp(method, "HEAD") == 0) curl.easy_setopt(easy, CURLOPT_NOBODY, 1L);
    else if (strcmp(method, "GET") != 0 || sends) {
        if (strcmp(method, "POST") != 0) curl.easy_setopt(easy, CURLOPT_CUSTOMREQUEST, method);
    }
    if (sends) {
        curl.easy_setopt(easy, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)request->body_length);
        curl.easy_setopt(easy, CURLOPT_COPYPOSTFIELDS, request->body_length > 0 ? request->body : "");
    }
    for (int i = 0; i < request->header_count; i++) transfer->headers = curl.slist_append(transfer->headers, request->headers[i]);
    /* No "Expect: 100-continue" before a large body, and no type for it that nobody gave. */
    if (!has_header(request, "expect")) transfer->headers = curl.slist_append(transfer->headers, "Expect:");
    if (sends && !has_header(request, "content-type")) transfer->headers = curl.slist_append(transfer->headers, "Content-Type:");
    curl.easy_setopt(easy, CURLOPT_HTTPHEADER, transfer->headers);

    if (curl.multi_add_handle(client->multi, easy) != CURLM_OK) {
        free_transfer(client, transfer);
        snprintf(error, size, "libcurl could not start a request to %s", request->url);
        return false;
    }
    transfer->next    = client->transfers;
    client->transfers = transfer;
    return true;
}

int client_count(const Client* client) { return client->socket_count; }

void client_watches(const Client* client, Watch* into) {
    for (int i = 0; i < client->socket_count; i++) {
        int what = client->sockets[i].what;
        into[i]  = (Watch){.fd        = client->sockets[i].fd,
                           .to_read   = what == CURL_POLL_IN || what == CURL_POLL_INOUT,
                           .to_write  = what == CURL_POLL_OUT || what == CURL_POLL_INOUT,
                           .is_socket = true};
    }
}

double client_timeout(const Client* client) {
    if (client->wakes_at < 0) return -1;
    double left = client->wakes_at - now();
    return left > 0 ? left : 0;
}

void client_ready(Client* client, const Watch* watches) {
    /* libcurl changes the sockets while it goes on, so this goes by the files that were waited for. */
    int count = watches != NULL ? client->socket_count : 0;
    for (int i = 0; i < count; i++) {
        if (!watches[i].is_ready) continue;
        int mask = (watches[i].to_read ? CURL_CSELECT_IN : 0) | (watches[i].to_write ? CURL_CSELECT_OUT : 0);
        curl.multi_socket_action(client->multi, watches[i].fd, mask, &client->running);
    }
    if (client->wakes_at >= 0 && client->wakes_at <= now()) {
        client->wakes_at = -1;
        curl.multi_socket_action(client->multi, CURL_SOCKET_TIMEOUT, 0, &client->running);
    }
}

bool client_busy(const Client* client) { return client->transfers != NULL; }

/* "host:port" of a URL, as far as it says them. */
static void host_of(const char* url, char* into, size_t size) {
    const char* start = url;
    for (const char* c = url; *c != '\0'; c++) {
        if (c[0] == ':' && c[1] == '/' && c[2] == '/') {
            start = c + 3;
            break;
        }
    }
    size_t length     = strcspn(start, "/?#");
    const char* at    = memchr(start, '@', length); /* user:password@ */
    if (at != NULL) {
        length -= (size_t)(at + 1 - start);
        start = at + 1;
    }
    snprintf(into, size, "%.*s", (int)length, start);
}

/* "host:port" without ":port". An address of IPv6 is in [ ]. */
static void without_port(char* host) {
    char* end   = host[0] == '[' ? strchr(host, ']') : host;
    char* colon = end != NULL ? strchr(end, ':') : NULL;
    if (colon != NULL) *colon = '\0';
}

/* What went wrong, in words that name the URL. */
static void describe(const Transfer* transfer, CURLcode code, char* into, size_t size) {
    char host[256];
    host_of(transfer->url, host, sizeof host);
    long os_error = 0;
    curl.easy_getinfo(transfer->easy, CURLINFO_OS_ERRNO, &os_error);
    char why[256];
    snprintf(why, sizeof why, "%s", transfer->error[0] != '\0' ? transfer->error : curl.easy_strerror(code));
    if (why[0] >= 'A' && why[0] <= 'Z' && !(why[1] >= 'A' && why[1] <= 'Z')) why[0] = (char)(why[0] - 'A' + 'a');
    switch (code) {
    case CURLE_COULDNT_CONNECT:
        if (os_error != 0) {
            snprintf(why, sizeof why, "%s", strerror((int)os_error));
            if (why[0] >= 'A' && why[0] <= 'Z' && !(why[1] >= 'A' && why[1] <= 'Z')) why[0] = (char)(why[0] - 'A' + 'a');
        }
        snprintf(into, size, "could not reach %s: %s", host, why);
        break;
    case CURLE_COULDNT_RESOLVE_HOST:
        without_port(host);
        snprintf(into, size, "could not find the address of %s", host);
        break;
    case CURLE_OPERATION_TIMEDOUT: {
        char seconds[64];
        snprintf(seconds, sizeof seconds, "%g", transfer->timeout);
        snprintf(into, size, "%s did not answer within %s second%s", transfer->url, seconds,
                 transfer->timeout == 1 ? "" : "s");
        break;
    }
    case CURLE_TOO_MANY_REDIRECTS:
        snprintf(into, size, "%s redirects more than %d times", transfer->url, REDIRECTS_MAX);
        break;
    case CURLE_UNSUPPORTED_PROTOCOL: {
        /* The URL itself was checked before, so it is a redirect, or an answer of HTTP/0.9: no status line. */
        long status = 0;
        curl.easy_getinfo(transfer->easy, CURLINFO_RESPONSE_CODE, &status);
        if (status >= 300 && status < 400)
            snprintf(into, size, "%s redirects to a URL that doesn't start with http:// or https://", transfer->url);
        else
            snprintf(into, size, "%s gave an answer that isn't HTTP", transfer->url);
        break;
    }
    case CURLE_WEIRD_SERVER_REPLY:
        snprintf(into, size, "%s gave an answer that isn't HTTP", transfer->url);
        break;
    case CURLE_PARTIAL_FILE:
        snprintf(into, size, "%s closed the connection before the whole answer came", host);
        break;
    case CURLE_URL_MALFORMAT:
        snprintf(into, size, "%s isn't a URL that can be fetched", transfer->url);
        break;
    case CURLE_GOT_NOTHING:
        snprintf(into, size, "%s closed the connection without an answer", host);
        break;
    case CURLE_PEER_FAILED_VERIFICATION:
    case CURLE_SSL_CONNECT_ERROR:
    case CURLE_SSL_CERTPROBLEM:
    case CURLE_SSL_CIPHER:
    case CURLE_SSL_CACERT_BADFILE:
        snprintf(into, size, "could not make a secure connection to %s: %s", host, why);
        break;
    case CURLE_SEND_ERROR:
    case CURLE_RECV_ERROR:
        snprintf(into, size, "the connection to %s broke: %s", host, why);
        break;
    case CURLE_WRITE_ERROR:
    case CURLE_OUT_OF_MEMORY:
        snprintf(into, size, "no memory left for the answer of %s", transfer->url);
        break;
    default:
        snprintf(into, size, "could not fetch %s: %s", transfer->url, why);
        break;
    }
}

bool client_finished(Client* client, void** owner, ClientReply* reply) {
    int      left;
    CURLMsg* message;
    while ((message = curl.multi_info_read(client->multi, &left)) != NULL) {
        if (message->msg != CURLMSG_DONE) continue;
        Transfer* transfer = NULL;
        curl.easy_getinfo(message->easy_handle, CURLINFO_PRIVATE, (char**)&transfer);
        CURLcode code = message->data.result;
        memset(reply, 0, sizeof *reply);
        if (code == CURLE_OK) {
            long status = 0;
            curl.easy_getinfo(transfer->easy, CURLINFO_RESPONSE_CODE, &status);
            reply->ok             = true;
            reply->status         = (int)status;
            reply->headers        = transfer->header_lines.chars;
            reply->headers_length = transfer->header_lines.length;
            reply->body           = transfer->body.chars;
            reply->body_length    = transfer->body.length;
            transfer->header_lines.chars = NULL;
            transfer->body.chars         = NULL;
        } else {
            describe(transfer, code, reply->error, sizeof reply->error);
        }
        *owner = transfer->owner;
        for (Transfer** link = &client->transfers; *link != NULL; link = &(*link)->next) {
            if (*link != transfer) continue;
            *link = transfer->next;
            break;
        }
        free_transfer(client, transfer);
        return true;
    }
    return false;
}
