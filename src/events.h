#ifndef SOLV_EVENTS_H
#define SOLV_EVENTS_H

#include "common.h"

/*
 * Waits for files to become ready, or for some time to pass: kqueue on macOS and the BSDs,
 * epoll on Linux. The tasks use it for standard input and for time.sleep, and it takes any
 * file, such as a socket.
 */

typedef struct {
    int fd; /* of the kqueue or epoll, or -1 until it is needed */
} Events;

/* A file to wait for, and whether it is ready. */
typedef struct {
    int  fd;
    bool to_write; /* or to read */
    bool is_ready;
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
