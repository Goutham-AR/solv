#if defined(__linux__)
#define _GNU_SOURCE /* for accept4() and MSG_NOSIGNAL */
#else
#define _DARWIN_C_SOURCE /* for SO_NOSIGPIPE */
#endif
#include "library_parts.h"
#include "object.h"
#include "tasks.h"
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#include <dlfcn.h>

/*
 * TCP sockets for the tasks, which std.http is built on. Each function that has to wait lets
 * only its own task wait, see tasks_wait_file(). Only std.http uses them for now, as functions
 * of its own that aren't pub, so that they can become std.net later without changing it.
 *
 * A socket is a number for Solv, its file descriptor. While one listens, Ctrl-C stops the waits
 * to accept, and std.http then closes what it has to.
 */

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0 /* macOS has SO_NOSIGPIPE on the socket in its place */
#endif

/*
 * The calls for sockets aren't linked, but looked up when the first socket is made: on macOS,
 * linking them alone makes every program start about 0.04 ms slower, measured, which programs
 * without sockets shouldn't pay for.
 */
#if defined(__linux__)
#define ACCEPT(X) X(accept4)
#else
#define ACCEPT(X) X(accept)
#endif
#define CALLS(X) ACCEPT(X) X(socket) X(bind) X(listen) X(recv) X(send) X(setsockopt) X(getsockname) \
    X(getaddrinfo) X(freeaddrinfo) X(gai_strerror) X(sigaction) X(fcntl)
#define AS_FIELD(name) __typeof__(name)* name;
static struct {
    CALLS(AS_FIELD)
} sys;
static bool sys_loaded;

static bool load_calls(VM* vm) {
    if (sys_loaded) return true;
    bool found = true;
#define LOOK_UP(name) found = found && (*(void**)&sys.name = dlsym(RTLD_DEFAULT, #name)) != NULL;
    CALLS(LOOK_UP)
#undef LOOK_UP
    if (!found) return vm_error(vm, "http: the system has no sockets");
    sys_loaded = true;
    return true;
}

/* How much one read takes at most. */
#define READ_SIZE 65536

/* ── Ctrl-C ── */

static volatile sig_atomic_t interrupted; /* Ctrl-C came while something listened */
static int                   alarm_pipe[2] = {-1, -1}; /* the signal writes to it, so that a wait ends */
static struct sigaction      old_action;
static int                   listener_count;
static bool                  stop_handled; /* the tasks have been stopped after the last Ctrl-C */

static void on_interrupt(int signal_number) {
    (void)signal_number;
    int saved   = errno;
    interrupted = 1;
    if (alarm_pipe[1] >= 0) {
        ssize_t written = write(alarm_pipe[1], "!", 1);
        (void)written; /* a full pipe will end the wait as well */
    }
    errno = saved;
}

static void make_nonblocking(int fd) {
    sys.fcntl(fd, F_SETFL, sys.fcntl(fd, F_GETFL) | O_NONBLOCK);
    sys.fcntl(fd, F_SETFD, sys.fcntl(fd, F_GETFD) | FD_CLOEXEC);
}

/* The source that ends a wait of the tasks when Ctrl-C comes. */
typedef struct {
    Source source;
} Alarm;

static Alarm* alarm_source; /* of the VM that uses sockets, or NULL */

static int alarm_count(Source* self) {
    (void)self;
    return alarm_pipe[0] >= 0 ? 1 : 0;
}

static void alarm_watches(Source* self, Watch* into) {
    (void)self;
    *into = (Watch){.fd = alarm_pipe[0], .to_read = true, .is_socket = true};
}

static double alarm_timeout(Source* self) {
    (void)self;
    return -1;
}

static void alarm_ready(VM* vm, Source* self, const Watch* watches) {
    (void)self;
    if (watches != NULL && watches[0].is_ready) {
        char drained[64];
        while (read(alarm_pipe[0], drained, sizeof drained) > 0) {}
    }
    if (interrupted && !stop_handled) {
        stop_handled = true;
        tasks_stop_files(vm);
    }
}

static bool alarm_busy(Source* self) {
    (void)self;
    return false;
}

static void alarm_free(Source* self) {
    free(self);
    alarm_source = NULL;
}

/* While something listens, Ctrl-C stops it. A second Ctrl-C ends the program as always. */
static void start_listening(VM* vm) {
    if (alarm_source == NULL) {
        alarm_source = calloc(1, sizeof(Alarm));
        if (alarm_source != NULL) {
            alarm_source->source = (Source){alarm_count, alarm_watches, alarm_timeout, alarm_ready, alarm_busy, alarm_free, NULL};
            tasks_add_source(vm, &alarm_source->source);
        }
    }
    if (listener_count++ > 0) return;
    interrupted  = 0;
    stop_handled = false;
    if (pipe(alarm_pipe) == 0) {
        make_nonblocking(alarm_pipe[0]);
        make_nonblocking(alarm_pipe[1]);
    } else {
        alarm_pipe[0] = alarm_pipe[1] = -1;
    }
    struct sigaction action;
    memset(&action, 0, sizeof action);
    action.sa_handler = on_interrupt;
    action.sa_flags   = SA_RESETHAND; /* the second one isn't caught */
    sigemptyset(&action.sa_mask);
    sys.sigaction(SIGINT, &action, &old_action);
}

static void stop_listening(void) {
    if (--listener_count > 0) return;
    sys.sigaction(SIGINT, &old_action, NULL);
    for (int i = 0; i < 2; i++) {
        if (alarm_pipe[i] >= 0) close(alarm_pipe[i]);
        alarm_pipe[i] = -1;
    }
    interrupted  = 0;
    stop_handled = false;
}

/* The sockets that listen, so that closing one knows it was one. */
static int* listeners;
static int  listeners_count, listeners_capacity;

static bool is_listener(int fd) {
    for (int i = 0; i < listeners_count; i++) {
        if (listeners[i] == fd) return true;
    }
    return false;
}

static void forget_listener(int fd) {
    for (int i = 0; i < listeners_count; i++) {
        if (listeners[i] != fd) continue;
        listeners[i] = listeners[--listeners_count];
        stop_listening();
        return;
    }
}

/* ── Helpers ── */

/* The number of a socket that Solv gives. */
static bool need_socket(VM* vm, const char* function, Value value, int* fd) {
    if (!load_calls(vm)) return false;
    if (!need_number(vm, function, value) || !need_whole(vm, function, "the socket", AS_NUMBER(value))) return false;
    double number = AS_NUMBER(value);
    if (number < 0 || number > INT32_MAX) return vm_error(vm, "%s: there is no socket %d", function, (int)number);
    *fd = (int)number;
    return true;
}

/* What strerror() says, with a small letter at the start, as in "connection refused". */
static void describe_error(int error, char* into, size_t size) {
    snprintf(into, size, "%s", strerror(error));
    if (into[0] >= 'A' && into[0] <= 'Z' && !(into[1] >= 'A' && into[1] <= 'Z')) into[0] = (char)(into[0] - 'A' + 'a');
}

static void set_up_connection(int fd) {
    make_nonblocking(fd);
    int yes = 1;
    sys.setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof yes); /* small answers go out at once */
#ifdef SO_NOSIGPIPE
    sys.setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof yes);
#endif
}

/* ── listen ── */

/* listen(host, port, into) -> string?: the socket and the port it got go into `into`, or it says what went wrong. */
static bool socket_listen(VM* vm, const Value* args, Value* result) {
    if (!load_calls(vm)) return false;
    if (!need_string(vm, "http.listen", args[0]) || !need_number(vm, "http.listen", args[1]) ||
        !need_list(vm, "http.listen", args[2]))
        return false;
    const char* host   = AS_CSTRING(args[0]);
    double      number = AS_NUMBER(args[1]);
    char        text[512];
    if (!(number >= 0 && number <= 65535 && number == (int)number)) {
        char port[NUMBER_TEXT_SIZE];
        format_number(number, port);
        snprintf(text, sizeof text, "could not listen on %s:%s: a port is a whole number from 0 to 65535", host, port);
        *result = string_value(vm, text, (int)strlen(text));
        return true;
    }
    int  port = (int)number;
    char service[16];
    snprintf(service, sizeof service, "%d", port);
    struct addrinfo hints, *found = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family   = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags    = AI_PASSIVE;
    int problem       = sys.getaddrinfo(host[0] != '\0' ? host : NULL, service, &hints, &found);
    if (problem != 0) {
        /* The words of gai_strerror differ between systems, and most often it means this. */
        if (problem == EAI_NONAME || problem == EAI_AGAIN || problem == EAI_FAIL)
            snprintf(text, sizeof text, "could not listen on %s:%d: could not find the address of %s", host, port, host);
        else
            snprintf(text, sizeof text, "could not listen on %s:%d: %s", host, port, sys.gai_strerror(problem));
        *result = string_value(vm, text, (int)strlen(text));
        return true;
    }
    int fd    = -1;
    int error = 0;
    for (struct addrinfo* address = found; address != NULL && fd < 0; address = address->ai_next) {
        fd = sys.socket(address->ai_family, address->ai_socktype, address->ai_protocol);
        if (fd < 0) {
            error = errno;
            continue;
        }
        int yes = 1;
        sys.setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
        if (sys.bind(fd, address->ai_addr, address->ai_addrlen) != 0 || sys.listen(fd, 1024) != 0) {
            error = errno;
            close(fd);
            fd = -1;
        }
    }
    sys.freeaddrinfo(found);
    if (fd < 0) {
        char why[256];
        describe_error(error, why, sizeof why);
        snprintf(text, sizeof text, "could not listen on %s:%d: %s", host, port, why);
        *result = string_value(vm, text, (int)strlen(text));
        return true;
    }
    make_nonblocking(fd);
    struct sockaddr_storage bound;
    socklen_t               length = sizeof bound;
    if (sys.getsockname(fd, (struct sockaddr*)&bound, &length) == 0) {
        if (bound.ss_family == AF_INET)  port = ntohs(((struct sockaddr_in*)&bound)->sin_port);
        if (bound.ss_family == AF_INET6) port = ntohs(((struct sockaddr_in6*)&bound)->sin6_port);
    }
    if (listeners_count == listeners_capacity) {
        int  capacity = listeners_capacity < 4 ? 4 : listeners_capacity * 2;
        int* grown    = realloc(listeners, sizeof(int) * (size_t)capacity);
        if (grown == NULL) {
            close(fd);
            *result = string_value(vm, "could not listen: no memory left", 32);
            return true;
        }
        listeners          = grown;
        listeners_capacity = capacity;
    }
    listeners[listeners_count++] = fd;
    start_listening(vm);
    ObjList* into = AS_LIST(args[2]);
    list_add(vm, into, NUMBER_VAL(fd));
    list_add(vm, into, NUMBER_VAL(port));
    *result = NIL_VAL;
    return true;
}

/* ── accept ── */

/* A new connection, or -1 if it can't wait any longer, or -2 after an error that may go away. */
static Value accepted(int listener, bool* done) {
    *done = true;
    while (true) {
#if defined(__linux__)
        int fd = sys.accept4(listener, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
#else
        int fd = sys.accept(listener, NULL, NULL);
#endif
        if (fd >= 0) {
            set_up_connection(fd);
            return NUMBER_VAL(fd);
        }
        if (errno == EINTR || errno == ECONNABORTED) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            *done = false;
            return NIL_VAL;
        }
        if (errno == EMFILE || errno == ENFILE || errno == ENOBUFS || errno == ENOMEM) return NUMBER_VAL(-2);
        return NUMBER_VAL(-1);
    }
}

static bool try_accept(VM* vm, ObjTask* task, FileEvent event, Value* result) {
    (void)vm;
    if (event != FILE_READY) {
        *result = NUMBER_VAL(-1);
        return true;
    }
    bool done;
    *result = accepted(task->fd, &done);
    return done;
}

/* accept(listener) -> number: the next connection, -1 once it is closed or stopped, -2 after an error that may go away. */
static bool socket_accept(VM* vm, const Value* args, Value* result) {
    int listener;
    if (!need_socket(vm, "http.accept", args[0], &listener)) return false;
    if (interrupted) {
        *result = NUMBER_VAL(-1);
        return true;
    }
    bool done;
    *result = accepted(listener, &done);
    if (done) return true;
    return tasks_wait_file(vm, listener, false, -1, true, try_accept, NIL_VAL);
}

/* ── read ── */

/* What the socket has: a string, "" at its end, or nil after an error. */
static Value received(VM* vm, int fd, bool* done) {
    static char buffer[READ_SIZE];
    *done = true;
    while (true) {
        ssize_t count = sys.recv(fd, buffer, sizeof buffer, 0);
        if (count >= 0) return string_value(vm, buffer, (int)count);
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            *done = false;
            return NIL_VAL;
        }
        return NIL_VAL;
    }
}

static bool try_read(VM* vm, ObjTask* task, FileEvent event, Value* result) {
    if (event != FILE_READY) {
        *result = NIL_VAL;
        return true;
    }
    bool done;
    *result = received(vm, task->fd, &done);
    return done;
}

/* read(socket, timeout) -> string?: what came, "" at the end, or nil after an error or `timeout` seconds (never below 0). */
static bool socket_read(VM* vm, const Value* args, Value* result) {
    int fd;
    if (!need_socket(vm, "http.read", args[0], &fd) || !need_number(vm, "http.read", args[1])) return false;
    bool done;
    *result = received(vm, fd, &done);
    if (done) return true;
    return tasks_wait_file(vm, fd, false, AS_NUMBER(args[1]), false, try_read, NIL_VAL);
}

/* ── write ── */

/* Sends what is left of `text` from `*progress` on. Returns true when that is all, or the socket can't take more. */
static bool sent(int fd, const ObjString* text, size_t* progress, bool* ok) {
    *ok = true;
    while (*progress < (size_t)text->length) {
        ssize_t count = sys.send(fd, text->chars + *progress, (size_t)text->length - *progress, MSG_NOSIGNAL);
        if (count >= 0) {
            *progress += (size_t)count;
            continue;
        }
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) return false;
        *ok = false;
        return true;
    }
    return true;
}

static bool try_write(VM* vm, ObjTask* task, FileEvent event, Value* result) {
    (void)vm;
    if (event != FILE_READY) {
        *result = BOOL_VAL(false);
        return true;
    }
    bool ok;
    if (!sent(task->fd, AS_STRING(task->sending), &task->progress, &ok)) return false;
    *result = BOOL_VAL(ok);
    return true;
}

/* write(socket, text, timeout) -> bool: all of it, or false if the other side has gone or the time is up. */
static bool socket_write(VM* vm, const Value* args, Value* result) {
    int fd;
    if (!need_socket(vm, "http.write", args[0], &fd) || !need_string(vm, "http.write", args[1]) ||
        !need_number(vm, "http.write", args[2]))
        return false;
    size_t progress = 0;
    bool   ok;
    if (sent(fd, AS_STRING(args[1]), &progress, &ok)) {
        *result = BOOL_VAL(ok);
        return true;
    }
    if (!tasks_wait_file(vm, fd, true, AS_NUMBER(args[2]), false, try_write, args[1])) {
        tasks_current(vm)->progress = progress;
        return false;
    }
    return true;
}

/* ── close ── */

/* close(socket): those that wait for it go on as if it had an error. */
static bool socket_close(VM* vm, const Value* args, Value* result) {
    int fd;
    if (!need_socket(vm, "http.close", args[0], &fd)) return false;
    tasks_file_closed(vm, fd);
    if (is_listener(fd)) forget_listener(fd);
    close(fd);
    *result = NIL_VAL;
    return true;
}

/* cancel(socket): those that wait for it go on as if it had an error, and it stays open. */
static bool socket_cancel(VM* vm, const Value* args, Value* result) {
    int fd;
    if (!need_socket(vm, "http.cancel", args[0], &fd)) return false;
    tasks_file_closed(vm, fd);
    *result = NIL_VAL;
    return true;
}

const LibraryFunction net_functions[] = {
    {"socket_listen", socket_listen}, {"socket_accept", socket_accept}, {"socket_read", socket_read},
    {"socket_write", socket_write},   {"socket_close", socket_close},   {"socket_cancel", socket_cancel},
    {NULL, NULL},
};
