#ifndef SOLV_CLIENT_H
#define SOLV_CLIENT_H

#include "common.h"
#include "events.h"

/*
 * The HTTP client of std.http, on libcurl's multi interface for now. No type of libcurl is
 * seen outside client.c, so that a client of our own can take its place later. libcurl is
 * loaded when the first request is made, so a program that makes none doesn't load it.
 *
 * It never waits itself: the tasks wait for its files and its time, see client_watches()
 * and client_timeout(), and then call client_ready().
 */

typedef struct Client Client;

typedef struct {
    const char*        method;
    const char*        url;
    const char* const* headers; /* "Name: value" */
    int                header_count;
    const char*        body;
    size_t             body_length;
    double             timeout; /* seconds for all of it, or 0 for no limit */
} ClientRequest;

/* What came back. The strings belong to whoever takes it, and are freed with free(). */
typedef struct {
    bool   ok;
    int    status;
    char*  headers; /* of the last answer, after any redirects: lines that end with "\r\n" */
    size_t headers_length;
    char*  body;
    size_t body_length;
    char   error[600]; /* if it isn't ok: what went wrong, with the URL */
} ClientReply;

/* NULL if libcurl can't be loaded, with why in `error`. */
Client* client_new(char* error, size_t size);
void    client_free(Client* client);

/* Starts a request. `owner` comes back with its reply. Returns false with why in `error`. */
bool client_start(Client* client, const ClientRequest* request, void* owner, char* error, size_t size);

/* The files that it waits for: how many, and those. */
int  client_count(const Client* client);
void client_watches(const Client* client, Watch* into);

/* Seconds until it needs client_ready() even if no file is ready, or below 0 for no time. */
double client_timeout(const Client* client);

/* After a wait: goes on with those of `watches` that are ready (NULL for none), and with its time. */
void client_ready(Client* client, const Watch* watches);

/* Whether requests are still going on. */
bool client_busy(const Client* client);

/* After client_ready(): a request that has ended, and its reply. Returns false when there is none. */
bool client_finished(Client* client, void** owner, ClientReply* reply);

#endif /* SOLV_CLIENT_H */
