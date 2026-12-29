#ifndef SOLV_EVENTS_H
#define SOLV_EVENTS_H

#include "common.h"

/*
 * Waits for files to become ready, or for some time to pass: kqueue on macOS and the BSDs,
 * epoll on Linux. The tasks use it for standard input, time.sleep and the sockets of std.http.
 */

typedef struct {
    int    fd;       /* of the kqueue or epoll, or -1 until it is needed */
    void*  changes;  /* room for the changes and events of one wait, see events.c */
    void*  found;
    int    capacity; /* of both */
} Events;

/* A file to wait for, and whether it is ready. Each file is in a wait at most once. */
typedef struct {
    int  fd;
    bool to_read;
    bool to_write;
    bool is_socket; /* so that it can't be a regular file, which is always ready, and that needs no look */
    bool is_ready;  /* for one of them, or it has an error */
} Watch;

void events_init(Events* events);
void events_free(Events* events);

/*
 * Waits until one of the files in `watches` is ready, or `timeout` seconds have passed, or
 * none if it is below 0. Sets `is_ready` of each. A file that can't be waited for, as a regular
 * file can't with epoll, is ready at once: reading it doesn't wait long anyway.
 */
void events_wait(Events* events, Watch* watches, int count, double timeout);

#endif /* SOLV_EVENTS_H */
