#if defined(__linux__)
#define _GNU_SOURCE /* for nanosleep() with -std=c11 */
#endif
#include "events.h"
#include <errno.h>
#include <limits.h>
#include <math.h>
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

/* More than any program waits for at once, so that the events of one wait fit in an array. */
#define WATCHES_MAX 64

void events_init(Events* events) { events->fd = -1; }

void events_free(Events* events) {
    if (events->fd >= 0) close(events->fd);
    events->fd = -1;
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
        watches[i].is_ready = always_ready(watches[i].fd);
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

#ifdef USE_KQUEUE

void events_wait(Events* events, Watch* watches, int count, double timeout) {
    if (mark_always_ready(watches, count)) return;
    if (count > WATCHES_MAX || !started(events)) {
        wait_plainly(watches, count, timeout);
        return;
    }
    struct kevent changes[WATCHES_MAX], found[WATCHES_MAX];
    for (int i = 0; i < count; i++) {
        /* Only once: one that nobody waits for any longer goes away after it is ready. */
        EV_SET(&changes[i], watches[i].fd, watches[i].to_write ? EVFILT_WRITE : EVFILT_READ, EV_ADD | EV_ONESHOT,
               0, 0, NULL);
    }
    struct timespec  limit;
    struct timespec* until = NULL;
    if (timeout >= 0) {
        if (timeout > 1e9) timeout = 1e9; /* about 30 years */
        limit = (struct timespec){.tv_sec = (time_t)timeout, .tv_nsec = (long)((timeout - floor(timeout)) * 1e9)};
        until = &limit;
    }
    int n = kevent(events->fd, changes, count, found, WATCHES_MAX, until);
    for (int k = 0; k < n; k++) {
        /* An error is a file that kqueue can't wait for. */
        for (int i = 0; i < count; i++) {
            bool same = (int)found[k].ident == watches[i].fd &&
                        found[k].filter == (watches[i].to_write ? EVFILT_WRITE : EVFILT_READ);
            if (same) watches[i].is_ready = true;
        }
    }
}

#else

void events_wait(Events* events, Watch* watches, int count, double timeout) {
    if (mark_always_ready(watches, count)) return;
    if (count > WATCHES_MAX || !started(events)) {
        wait_plainly(watches, count, timeout);
        return;
    }
    bool any_ready = false;
    for (int i = 0; i < count; i++) {
        struct epoll_event event = {.events = (watches[i].to_write ? EPOLLOUT : EPOLLIN) | EPOLLONESHOT};
        event.data.fd            = watches[i].fd;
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
    struct epoll_event found[WATCHES_MAX];
    int n = epoll_wait(events->fd, found, WATCHES_MAX, milliseconds);
    for (int k = 0; k < n; k++) {
        for (int i = 0; i < count; i++) {
            if (found[k].data.fd == watches[i].fd) watches[i].is_ready = true;
        }
    }
}

#endif
