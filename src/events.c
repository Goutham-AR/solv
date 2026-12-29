#if defined(__linux__)
#define _GNU_SOURCE /* for nanosleep() with -std=c11 */
#endif
#include "events.h"
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
#define USE_KQUEUE 1
#include <sys/event.h>
#elif defined(__linux__)
#define USE_EPOLL 1
#include <sys/epoll.h>
#else
#error "solv needs kqueue or epoll"
#endif

/* The least room that is made, so that a few more files later need no more memory. */
#define WATCHES_SMALL 16

void events_init(Events* events) {
    events->fd       = -1;
    events->changes  = NULL;
    events->found    = NULL;
    events->capacity = 0;
}

void events_free(Events* events) {
    if (events->fd >= 0) close(events->fd);
    free(events->changes);
    free(events->found);
    events_init(events);
}

/* Starts the kqueue or epoll. Returns false if the system has none to give. */
static bool started(Events* events) {
    if (events->fd >= 0) return true;
#ifdef USE_KQUEUE
    events->fd = kqueue();
#else
    events->fd = epoll_create1(EPOLL_CLOEXEC);
#endif
    return events->fd >= 0;
}

/* Room for `count` changes and as many events of `size` bytes each. Returns false without memory. */
static bool make_room(Events* events, int count, size_t size) {
    if (count <= events->capacity) return true;
    int capacity = events->capacity < WATCHES_SMALL ? WATCHES_SMALL : events->capacity;
    while (capacity < count) capacity *= 2;
    void* changes = realloc(events->changes, size * (size_t)capacity);
    if (changes == NULL) return false;
    events->changes = changes;
    void* found     = realloc(events->found, size * (size_t)capacity);
    if (found == NULL) return false;
    events->found    = found;
    events->capacity = capacity;
    return true;
}

/*
 * Whether reading a file never waits long, as with a regular one. Neither kqueue nor epoll
 * tells when it has ended, so such a file is always ready.
 */
static bool always_ready(int fd) {
    struct stat info;
    return fstat(fd, &info) != 0 || S_ISREG(info.st_mode) || S_ISDIR(info.st_mode);
}

/* Marks those that are always ready. Returns whether there are any. */
static bool mark_always_ready(Watch* watches, int count) {
    bool any = false;
    for (int i = 0; i < count; i++) {
        watches[i].is_ready = !watches[i].is_socket && always_ready(watches[i].fd);
        any                 = any || watches[i].is_ready;
    }
    return any;
}

/* Waits without a kqueue or epoll: only for the time, with every file ready. */
static void wait_plainly(Watch* watches, int count, double timeout) {
    if (count > 0) {
        for (int i = 0; i < count; i++) watches[i].is_ready = true;
        return;
    }
    if (timeout < 0) return;
    struct timespec wait = {.tv_sec = (time_t)timeout, .tv_nsec = (long)((timeout - floor(timeout)) * 1e9)};
    while (nanosleep(&wait, &wait) != 0 && errno == EINTR) {}
}

/*
 * A file that was in an earlier wait, and isn't in this one, can still be ready from then. Its
 * event carries the place it had then, so each one is only taken if that place has the same
 * file now, and waits for what it tells.
 */

#ifdef USE_KQUEUE

void events_wait(Events* events, Watch* watches, int count, double timeout) {
    if (mark_always_ready(watches, count)) return;
    /* a file can be waited for to read and to write, which are two changes */
    if (!started(events) || !make_room(events, 2 * count + 1, sizeof(struct kevent))) {
        wait_plainly(watches, count, timeout);
        return;
    }
    struct kevent* changes = events->changes;
    struct kevent* found   = events->found;
    int            n       = 0;
    for (int i = 0; i < count; i++) {
        /* Only once: one that nobody waits for any longer goes away after it is ready. */
        void* place = (void*)(intptr_t)i;
        if (watches[i].to_read) EV_SET(&changes[n++], watches[i].fd, EVFILT_READ, EV_ADD | EV_ONESHOT, 0, 0, place);
        if (watches[i].to_write) EV_SET(&changes[n++], watches[i].fd, EVFILT_WRITE, EV_ADD | EV_ONESHOT, 0, 0, place);
    }
    struct timespec  limit;
    struct timespec* until = NULL;
    if (timeout >= 0) {
        if (timeout > 1e9) timeout = 1e9; /* about 30 years */
        limit = (struct timespec){.tv_sec = (time_t)timeout, .tv_nsec = (long)((timeout - floor(timeout)) * 1e9)};
        until = &limit;
    }
    int got = kevent(events->fd, changes, n, found, n + 1, until);
    for (int k = 0; k < got; k++) {
        intptr_t i = (intptr_t)found[k].udata;
        if (i < 0 || i >= count || (int)found[k].ident != watches[i].fd) continue;
        /* An error is a file that kqueue can't wait for. */
        bool wanted = (found[k].flags & EV_ERROR) != 0 || (found[k].filter == EVFILT_READ && watches[i].to_read) ||
                      (found[k].filter == EVFILT_WRITE && watches[i].to_write);
        if (wanted) watches[i].is_ready = true;
    }
}

#else

void events_wait(Events* events, Watch* watches, int count, double timeout) {
    if (mark_always_ready(watches, count)) return;
    if (!started(events) || !make_room(events, count + 1, sizeof(struct epoll_event))) {
        wait_plainly(watches, count, timeout);
        return;
    }
    bool any_ready = false;
    for (int i = 0; i < count; i++) {
        u32 kinds = (watches[i].to_read ? EPOLLIN : 0) | (watches[i].to_write ? EPOLLOUT : 0);
        struct epoll_event event = {.events = kinds | EPOLLONESHOT};
        event.data.u64           = (uint64_t)(u32)watches[i].fd << 32 | (u32)i;
        int done = epoll_ctl(events->fd, EPOLL_CTL_MOD, watches[i].fd, &event);
        if (done != 0 && errno == ENOENT) done = epoll_ctl(events->fd, EPOLL_CTL_ADD, watches[i].fd, &event);
        if (done != 0) { /* such as a regular file */
            watches[i].is_ready = true;
            any_ready           = true;
        }
    }
    int milliseconds = -1;
    if (any_ready)         milliseconds = 0;
    else if (timeout >= 0) milliseconds = timeout * 1000 >= INT_MAX ? INT_MAX : (int)ceil(timeout * 1000);
    struct epoll_event* found = events->found;
    int got = epoll_wait(events->fd, found, count + 1, milliseconds);
    for (int k = 0; k < got; k++) {
        int64_t i  = (int64_t)(found[k].data.u64 & 0xFFFFFFFFu);
        int     fd = (int)(u32)(found[k].data.u64 >> 32);
        if (i >= count || fd != watches[i].fd) continue;
        u32  kinds  = found[k].events;
        bool wanted = (kinds & (EPOLLERR | EPOLLHUP)) != 0 || ((kinds & EPOLLIN) && watches[i].to_read) ||
                      ((kinds & EPOLLOUT) && watches[i].to_write);
        if (wanted) watches[i].is_ready = true;
    }
}

#endif
