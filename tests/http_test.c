/*
 * Tests of the server of std.http with raw sockets, for what a client such as libcurl
 * never sends: broken requests, requests in pieces, several on one connection, slow
 * clients and Ctrl-C.
 *
 * Usage: http_test <path-to-solv>
 *
 * It writes a server in Solv to a temporary folder, runs it, and talks to it on
 * 127.0.0.1 at the port that the system picked, so that several can run at once.
 */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#define _DEFAULT_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static const char* SERVER =
    "use std.http { Request, Response, Router };\n"
    "use std.http;\n"
    "use std.result { Result };\n"
    "use std.strings;\n"
    "use std.system;\n"
    "use std.time;\n"
    "def app: Router = http.router();\n"
    "app.timeout = 1;\n"
    "app.max_header = 4096;\n"
    "app.max_body = 100000;\n"
    "app.get(\"/\", def(req: Request) -> Response = http.text(200, \"hello\"));\n"
    "app.post(\"/echo\", def(req: Request) -> Response = http.text(200, req.body));\n"
    "app.get(\"/slow\", def(req: Request) -> Response {\n"
    "  time.sleep(0.5);\n"
    "  http.text(200, \"slow\")\n"
    "});\n"
    "app.get(\"/headers\", def(req: Request) -> Response = http.text(200, req.headers[\"x-twice\"]));\n"
    "app.get(\"/big\", def(req: Request) -> Response {\n"
    "  def body = \"0123456789abcdef\";\n"
    "  for def i = 0; i < 18; i = i + 1 { body = body + body; }\n"
    "  http.text(200, body)\n"
    "});\n"
    "app.get(\"/sleep\", def(req: Request) -> Response {\n"
    "  time.sleep(30);\n"
    "  http.text(200, \"woke\")\n"
    "});\n"
    "def main() {\n"
    "  def server = match http.listen(app, \"127.0.0.1\", 0) {\n"
    "    Result.Ok(s) => s,\n"
    "    Result.Err(problem) => { print(problem); return; },\n"
    "  };\n"
    "  print(server.port);\n"
    "  if len(system.args()) > 0 { time.sleep(30); return; }\n" /* busy, and not serving */
    "  print(server.serve());\n"
    "}\n"
    "main();\n";

/* Requests to a server that answers what std.http's never does. Its address comes as the argument. */
static const char* CLIENT =
    "use std.http;\n"
    "use std.result { Result };\n"
    "use std.strings;\n"
    "use std.system;\n"
    "def base = system.args()[0];\n"
    "for path in [\"/twice\", \"/gzip\", \"/close\", \"/garbage\", \"/weird\", \"/short\"] {\n"
    "  match http.get(base + path, 5) {\n"
    "    Result.Ok(r) => print(path + \" \" + strings.from(r.status) + \" \" + strings.from(r.headers) + \" \" + r.body),\n"
    "    Result.Err(problem) => print(path + \" Err \" + strings.replace(problem, base, \"BASE\")),\n"
    "  }\n"
    "}\n";

static const struct {
    const char* path;
    const char* answer; /* NULL: the connection closes */
    size_t      length;
} FAKE[] = {
    {"/twice", "HTTP/1.1 200 OK\r\nSet-Cookie: a=1\r\nX-Case: one\r\nset-cookie: b=2\r\nContent-Length: 2\r\n\r\nok", 0},
    {"/gzip",
     "HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\nContent-Length: 31\r\n\r\n"
     "\x1f\x8b\x08\x00\x00\x00\x00\x00\x02\xff\xcb\x48\xcd\xc9\xc9\xd7\x51\x48\xaf\xca\x2c\x00\x00\x4a\x9b\xb1\x5c\x0b\x00\x00\x00",
     63 + 31},
    {"/close", NULL, 0},
    {"/garbage", "hello\r\n\r\n", 0},
    {"/weird", "HTTP/1.1 2000 OK\r\n\r\n", 0},
    {"/short", "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nhalf", 0},
};

static int failures = 0;
static int checks   = 0;

static void check(bool ok, const char* format, ...) {
    checks++;
    if (ok) return;
    failures++;
    va_list args;
    va_start(args, format);
    fprintf(stderr, "FAIL ");
    vfprintf(stderr, format, args);
    fprintf(stderr, "\n");
    va_end(args);
}

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* ── The server ── */

typedef struct {
    pid_t pid;
    int   out;  /* its stdout */
    int   port;
    char  err_path[600]; /* room for the folder and "/stderr.txt" */
} Server;

static char folder[512];

/* With `busy`, it listens and sleeps, and doesn't serve. */
static bool start_server(const char* solv, Server* server, const char* busy) {
    char script[600];
    snprintf(script, sizeof script, "%s/server.slv", folder);
    FILE* file = fopen(script, "w");
    if (file == NULL) return false;
    fputs(SERVER, file);
    fclose(file);
    snprintf(server->err_path, sizeof server->err_path, "%s/stderr.txt", folder);
    int pipes[2];
    if (pipe(pipes) != 0) return false;
    server->pid = fork();
    if (server->pid < 0) return false;
    if (server->pid == 0) {
        dup2(pipes[1], 1);
        int err = open(server->err_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (err >= 0) dup2(err, 2);
        close(pipes[0]);
        close(pipes[1]);
        execl(solv, solv, script, busy, (char*)NULL);
        _exit(127);
    }
    close(pipes[1]);
    server->out = pipes[0];
    char   line[64] = "";
    size_t length   = 0;
    double until    = now() + 10;
    while (length < sizeof line - 1 && memchr(line, '\n', length) == NULL && now() < until) {
        struct pollfd p = {server->out, POLLIN, 0};
        if (poll(&p, 1, 200) <= 0) continue;
        ssize_t got = read(server->out, line + length, sizeof line - 1 - length);
        if (got <= 0) break;
        length += (size_t)got;
        line[length] = '\0';
    }
    server->port = atoi(line);
    return server->port > 0;
}

/* What the server printed after its port, once it has ended, and how it ended. */
static int stop_server(Server* server, double seconds, char* out, size_t size) {
    int    status = -1;
    double until  = now() + seconds;
    while (now() < until) {
        pid_t done = waitpid(server->pid, &status, WNOHANG);
        if (done == server->pid) break;
        status = -1;
        usleep(10000);
    }
    if (status == -1) {
        kill(server->pid, SIGKILL);
        waitpid(server->pid, &status, 0);
        status = -2;
    }
    size_t length = 0;
    for (;;) {
        if (length + 1 >= size) break;
        ssize_t got = read(server->out, out + length, size - 1 - length);
        if (got <= 0) break;
        length += (size_t)got;
    }
    out[length] = '\0';
    close(server->out);
    return status;
}

/* ── Clients ── */

static int connect_to(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_in address;
    memset(&address, 0, sizeof address);
    address.sin_family      = AF_INET;
    address.sin_port        = htons((unsigned short)port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (struct sockaddr*)&address, sizeof address) != 0) {
        close(fd);
        return -1;
    }
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
#ifdef SO_NOSIGPIPE
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    return fd;
}

static bool send_all(int fd, const char* text, size_t length) {
    while (length > 0) {
        ssize_t sent = send(fd, text, length, 0);
        if (sent < 0 && errno == EINTR) continue;
        if (sent <= 0) return false;
        text += sent;
        length -= (size_t)sent;
    }
    return true;
}

static bool send_text(int fd, const char* text) { return send_all(fd, text, strlen(text)); }

typedef struct {
    char*  text;
    size_t length;
    bool   closed; /* the server closed the connection */
} Got;

/* Reads until the connection closes, `answers` answers have come whole, or the time is up. */
static Got receive(int fd, int answers, double seconds) {
    Got    got      = {malloc(1 << 20), 0, false};
    size_t capacity = 1 << 20;
    double until    = now() + seconds;
    int    complete = 0;
    while (complete < answers && now() < until) {
        struct pollfd p = {fd, POLLIN, 0};
        int           wait = (int)((until - now()) * 1000);
        if (poll(&p, 1, wait < 1 ? 1 : wait) <= 0) continue;
        if (got.length + 65536 + 1 > capacity) { /* and the '\0' after it */
            capacity *= 2;
            got.text = realloc(got.text, capacity);
        }
        ssize_t n = recv(fd, got.text + got.length, 65536, 0);
        if (n <= 0) {
            got.closed = true;
            break;
        }
        got.length += (size_t)n;
        got.text[got.length] = '\0';
        /* Counts the whole answers so far, by their Content-Length. */
        complete      = 0;
        const char* at = got.text;
        for (;;) {
            const char* end = strstr(at, "\r\n\r\n");
            if (end == NULL) break;
            const char* length_at = strstr(at, "Content-Length: ");
            size_t      body      = length_at != NULL && length_at < end ? (size_t)atol(length_at + 16) : 0;
            if (strncmp(at, "HTTP/1.1 1", 10) == 0) body = 0; /* 100 Continue */
            if ((size_t)(end + 4 - got.text) + body > got.length) break;
            if (strncmp(at, "HTTP/1.1 1", 10) != 0) complete++;
            at = end + 4 + body;
        }
    }
    if (got.text != NULL && got.length == 0) got.text[0] = '\0';
    return got;
}

/* Whether the server closes the connection within `seconds`, after what it has sent. */
static bool closes(int fd, double seconds) {
    double until = now() + seconds;
    char   buffer[4096];
    while (now() < until) {
        struct pollfd p = {fd, POLLIN, 0};
        if (poll(&p, 1, 50) <= 0) continue;
        ssize_t n = recv(fd, buffer, sizeof buffer, 0);
        if (n <= 0) return true;
    }
    return false;
}

static int status_of(const char* text) {
    if (strncmp(text, "HTTP/1.1 100", 12) == 0) {
        const char* next = strstr(text, "\r\n\r\n");
        if (next != NULL) text = next + 4;
    }
    return strncmp(text, "HTTP/1.1 ", 9) == 0 ? atoi(text + 9) : 0;
}

static int count_of(const char* text, const char* part) {
    int count = 0;
    for (const char* at = strstr(text, part); at != NULL; at = strstr(at + 1, part)) count++;
    return count;
}

/* One request on a connection of its own, and the status of the answer, or 0 for none. */
static int ask(int port, const char* request, size_t length, bool* closed) {
    int fd = connect_to(port);
    if (fd < 0) return -1;
    send_all(fd, request, length);
    Got got = receive(fd, 1, 5);
    int status = status_of(got.text);
    if (closed != NULL) *closed = got.closed || closes(fd, 3);
    free(got.text);
    close(fd);
    return status;
}

/* Whether the server still answers. */
static bool alive(int port) {
    const char* request = "GET / HTTP/1.1\r\nHost: x\r\n\r\n";
    return ask(port, request, strlen(request), NULL) == 200;
}

/* ── Tests ── */

static void bad_requests(int port) {
    static const struct {
        const char* request;
        int         status;
    } cases[] = {
        {"garbage\r\n\r\n", 400},
        {"GET\r\n\r\n", 400},
        {"GET / HTTP/1.1\r\n\r\n", 400},                                     /* no Host */
        {"GET / HTTP/2.0\r\nHost: x\r\n\r\n", 505},
        {"GET / HTTX/1.1\r\nHost: x\r\n\r\n", 400},
        {"get / HTTP/1.1\r\nHost: x\r\n\r\n", 400},
        {"GET  / HTTP/1.1\r\nHost: x\r\n\r\n", 400},
        {"GET nothing HTTP/1.1\r\nHost: x\r\n\r\n", 400},
        {"GET / HTTP/1.1\r\nHost: x\r\nno colon\r\n\r\n", 400},
        {"GET / HTTP/1.1\r\nHost: x\r\nName : value\r\n\r\n", 400},
        {"GET / HTTP/1.1\r\nHost: x\r\n: value\r\n\r\n", 400},
        {"GET / HTTP/1.1\r\nHost: x\r\nHost: y\r\n\r\n", 400},
        {"POST /echo HTTP/1.1\r\nHost: x\r\nContent-Length: 1\r\nContent-Length: 1\r\n\r\nab", 400},
        {"POST /echo HTTP/1.1\r\nHost: x\r\nContent-Length: -1\r\n\r\n", 400},
        {"POST /echo HTTP/1.1\r\nHost: x\r\nContent-Length: 1e3\r\n\r\n", 400},
        {"POST /echo HTTP/1.1\r\nHost: x\r\nContent-Length: 99999999999999999999\r\n\r\n", 400},
        {"POST /echo HTTP/1.1\r\nHost: x\r\nContent-Length: 3\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n", 400},
        {"POST /echo HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: gzip\r\n\r\n", 501},
        {"POST /echo HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\n", 400},
        {"POST /echo HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabcXY0\r\n\r\n", 400},
        {"POST /echo HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\nffffffffffffffffff\r\n", 400},
        {"POST /echo HTTP/1.1\r\nHost: x\r\nContent-Length: 200000\r\n\r\n", 413},
        {"POST /echo HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n30000\r\n", 413},
        {"GET /%zz HTTP/1.1\r\nHost: x\r\n\r\n", 400},
        {"GET /%4z HTTP/1.1\r\nHost: x\r\n\r\n", 400},
        {"GET /?a=%g0 HTTP/1.1\r\nHost: x\r\n\r\n", 400},
        {"GET /nowhere HTTP/1.1\r\nHost: x\r\n\r\n", 404},
        {"DELETE / HTTP/1.1\r\nHost: x\r\n\r\n", 405},
        {"BREW / HTTP/1.1\r\nHost: x\r\n\r\n", 405},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        bool closed = false;
        int  status = ask(port, cases[i].request, strlen(cases[i].request), &closed);
        check(status == cases[i].status, "%.40s... gives %d, not %d", cases[i].request, status, cases[i].status);
        if (cases[i].status >= 400 && cases[i].status != 404 && cases[i].status != 405)
            check(closed, "the connection closes after %d", cases[i].status);
    }

    /* Headers that are too long, one line and in all */
    char* big = malloc(20000);
    snprintf(big, 20000, "GET / HTTP/1.1\r\nHost: x\r\nX-Long: %0*d\r\n\r\n", 5000, 0);
    check(ask(port, big, strlen(big), NULL) == 431, "a header of 5000 bytes gives 431");
    size_t length = (size_t)snprintf(big, 20000, "GET / HTTP/1.1\r\nHost: x\r\n");
    for (int i = 0; i < 600; i++) length += (size_t)snprintf(big + length, 20000 - length, "X-%d: 1\r\n", i);
    snprintf(big + length, 20000 - length, "\r\n");
    check(ask(port, big, strlen(big), NULL) == 431, "600 headers give 431");
    memset(big, 'a', 19999);
    big[19999] = '\0';
    check(ask(port, big, 19999, NULL) == 431, "20000 bytes without a line end give 431");
    free(big);

    /* Bytes that aren't text, and a NUL */
    const char binary[] = "\x16\x03\x01\x02\x00\x01\x00\x01\xfc\x03\x03\r\n\r\n";
    int        status   = ask(port, binary, sizeof binary - 1, NULL);
    check(status == 400, "TLS bytes give 400, not %d", status);
    const char nul[] = "GET /\0 HTTP/1.1\r\nHost: x\r\n\r\n";
    status           = ask(port, nul, sizeof nul - 1, NULL);
    check(status == 404 || status == 400, "a NUL in the path gives 400 or 404, not %d", status);
    check(alive(port), "the server still answers after bad requests");
}

static void keep_alive(int port) {
    int fd = connect_to(port);
    send_text(fd, "GET / HTTP/1.1\r\nHost: x\r\n\r\n");
    Got first = receive(fd, 1, 5);
    check(status_of(first.text) == 200 && !first.closed, "the first answer on a connection");
    send_text(fd, "POST /echo HTTP/1.1\r\nHost: x\r\nContent-Length: 4\r\n\r\nping");
    Got second = receive(fd, 1, 5);
    check(status_of(second.text) == 200 && strstr(second.text, "\r\n\r\nping") != NULL, "a second answer on it: %s", second.text);
    /* Three at once, the last of which closes it */
    send_text(fd, "GET / HTTP/1.1\r\nHost: x\r\n\r\nPOST /echo HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n"
                  "2\r\nab\r\n1;ext=1\r\nc\r\n0\r\nTrailer: 1\r\n\r\nGET /nowhere HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
    Got three = receive(fd, 3, 5);
    check(count_of(three.text, "HTTP/1.1 200") == 2 && count_of(three.text, "HTTP/1.1 404") == 1,
          "three requests in one piece get three answers: %s", three.text);
    check(strstr(three.text, "\r\n\r\nabc") != NULL, "a chunked body with an extension and a trailer");
    check(strstr(three.text, "Connection: close") != NULL, "the last answer says that it closes");
    check(three.closed || closes(fd, 2), "Connection: close closes it");
    free(first.text);
    free(second.text);
    free(three.text);
    close(fd);

    /* HTTP/1.0 closes, unless it asks for keep-alive */
    fd = connect_to(port);
    send_text(fd, "GET / HTTP/1.0\r\n\r\n");
    Got old = receive(fd, 1, 5);
    check(status_of(old.text) == 200 && strstr(old.text, "keep-alive") == NULL && (old.closed || closes(fd, 0.5)),
          "HTTP/1.0 closes after the answer, before the idle timeout: %s", old.text);
    free(old.text);
    close(fd);
    fd = connect_to(port);
    send_text(fd, "GET / HTTP/1.0\r\nConnection: Keep-Alive\r\n\r\n");
    Got kept = receive(fd, 1, 5);
    check(strstr(kept.text, "Connection: keep-alive") != NULL && !closes(fd, 0.2), "HTTP/1.0 with keep-alive stays open");
    send_text(fd, "GET / HTTP/1.0\r\n\r\n");
    Got after = receive(fd, 1, 5);
    check(status_of(after.text) == 200, "and answers again");
    free(kept.text);
    free(after.text);
    close(fd);

    /* HEAD, and Expect: 100-continue */
    fd = connect_to(port);
    send_text(fd, "HEAD / HTTP/1.1\r\nHost: x\r\n\r\n");
    Got head = receive(fd, 1, 0.3); /* which waits for a body by the Content-Length, which HEAD has not */
    check(status_of(head.text) == 200 && strstr(head.text, "Content-Length: 5\r\n") != NULL &&
              strcmp(strstr(head.text, "\r\n\r\n"), "\r\n\r\n") == 0,
          "HEAD has the length but no body: %s", head.text);
    send_text(fd, "POST /echo HTTP/1.1\r\nHost: x\r\nContent-Length: 3\r\nExpect: 100-continue\r\n\r\n");
    Got go_on = receive(fd, 1, 0.5); /* only the 100, which isn't counted */
    check(strncmp(go_on.text, "HTTP/1.1 100 Continue\r\n\r\n", 25) == 0, "100 Continue: %s", go_on.text);
    send_text(fd, "abc");
    Got echoed = receive(fd, 1, 5);
    check(strstr(echoed.text, "\r\n\r\nabc") != NULL, "then the body: %s", echoed.text);
    free(head.text);
    free(go_on.text);
    free(echoed.text);
    close(fd);
}

static void pieces_and_slow_clients(int port) {
    /* A request one byte at a time */
    const char* request = "POST /echo HTTP/1.1\r\nHost: x\r\nContent-Length: 5\r\n\r\nhello";
    int         fd      = connect_to(port);
    for (const char* c = request; *c != '\0'; c++) {
        send_all(fd, c, 1);
        usleep(500);
    }
    Got got = receive(fd, 1, 5);
    check(strstr(got.text, "\r\n\r\nhello") != NULL, "a request in pieces of one byte");
    free(got.text);
    close(fd);

    /* A slow client doesn't hold up a fast one. */
    int slow = connect_to(port);
    send_text(slow, "POST /echo HTTP/1.1\r\nHost: x\r\nContent-Length: 10\r\n\r\nhalf");
    double started = now();
    check(alive(port), "a fast client next to a slow one");
    check(now() - started < 0.5, "is answered at once, in %.3f s", now() - started);
    /* Neither does a slow handler. */
    int sleeper = connect_to(port);
    send_text(sleeper, "GET /slow HTTP/1.1\r\nHost: x\r\n\r\n");
    started = now();
    check(alive(port), "a fast request next to a slow handler");
    check(now() - started < 0.3, "is answered at once, in %.3f s", now() - started);
    send_text(slow, "-the rest");
    Got late = receive(slow, 1, 5);
    check(strstr(late.text, "\r\n\r\nhalf-the r") != NULL, "the slow client gets its answer");
    Got slept = receive(sleeper, 1, 5);
    check(strstr(slept.text, "\r\n\r\nslow") != NULL, "and so does the slow handler");
    free(late.text);
    free(slept.text);
    close(slow);
    close(sleeper);

    /* A client that goes away in the middle, and one that never takes its answer */
    fd = connect_to(port);
    send_text(fd, "POST /echo HTTP/1.1\r\nHost: x\r\nContent-Length: 100\r\n\r\nshort");
    close(fd);
    fd = connect_to(port);
    char* big = malloc(100200);
    int   head = snprintf(big, 200, "POST /echo HTTP/1.1\r\nHost: x\r\nContent-Length: 99000\r\n\r\n");
    memset(big + head, 'x', 99000);
    send_all(fd, big, (size_t)head + 99000);
    struct linger now_please = {1, 0};
    setsockopt(fd, SOL_SOCKET, SO_LINGER, &now_please, sizeof now_please);
    close(fd); /* with a reset */
    free(big);
    check(alive(port), "the server still answers after clients that went away");

    /* An idle connection closes after the timeout, which is 1 second here. */
    fd = connect_to(port);
    started = now();
    check(closes(fd, 3), "an idle connection closes");
    check(now() - started > 0.8 && now() - started < 2.5, "after the timeout, in %.2f s", now() - started);
    close(fd);
    fd = connect_to(port);
    send_text(fd, "GET / HTTP/1.1\r\n");
    started = now();
    Got stalled = receive(fd, 1, 3);
    check(stalled.length == 0 && stalled.closed, "a request that stops in the middle closes: %s", stalled.text);
    check(now() - started < 2.5, "after the timeout, in %.2f s", now() - started);
    free(stalled.text);
    close(fd);
}

static void many_at_once(int port) {
    enum { COUNT = 100 };
    int  fds[COUNT];
    char requests[COUNT][100];
    /* Half of each first, so that all are open and waiting at once */
    for (int i = 0; i < COUNT; i++) {
        fds[i] = connect_to(port);
        snprintf(requests[i], sizeof requests[i], "POST /echo HTTP/1.1\r\nHost: x\r\nContent-Length: 4\r\n\r\n%04d", i);
        if (fds[i] >= 0) send_all(fds[i], requests[i], 20);
    }
    for (int i = 0; i < COUNT; i++) {
        if (fds[i] >= 0) send_text(fds[i], requests[i] + 20);
    }
    int right = 0;
    for (int i = 0; i < COUNT; i++) {
        if (fds[i] < 0) continue;
        Got  got = receive(fds[i], 1, 10);
        char want[16];
        snprintf(want, sizeof want, "\r\n\r\n%04d", i);
        if (strstr(got.text, want) != NULL) right++;
        free(got.text);
        close(fds[i]);
    }
    check(right == COUNT, "%d connections at once get their own answers, not %d", COUNT, right);
}

/* A header that comes twice is one, with both values. */
static void twice(int port) {
    int fd = connect_to(port);
    send_text(fd, "GET /headers HTTP/1.1\r\nHost: x\r\nX-Twice: a\r\nx-twice: b\r\n\r\n");
    Got got = receive(fd, 1, 5);
    check(strstr(got.text, "\r\n\r\na, b") != NULL, "a header that comes twice: %s", got.text);
    free(got.text);
    close(fd);
}

/* The client against a server that answers what std.http's never does. */
static void fake_server(const char* solv) {
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in address;
    memset(&address, 0, sizeof address);
    address.sin_family      = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t length        = sizeof address;
    if (listener < 0 || bind(listener, (struct sockaddr*)&address, sizeof address) != 0 || listen(listener, 16) != 0 ||
        getsockname(listener, (struct sockaddr*)&address, &length) != 0) {
        check(false, "the fake server listens");
        return;
    }
    int  port = ntohs(address.sin_port);
    char script[600], base[64], out_path[600];
    snprintf(script, sizeof script, "%s/client.slv", folder);
    snprintf(out_path, sizeof out_path, "%s/client.txt", folder);
    snprintf(base, sizeof base, "http://127.0.0.1:%d", port);
    FILE* file = fopen(script, "w");
    if (file == NULL) return;
    fputs(CLIENT, file);
    fclose(file);
    pid_t pid = fork();
    if (pid == 0) {
        int out = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
        dup2(out, 1);
        dup2(out, 2);
        close(listener);
        execl(solv, solv, script, base, (char*)NULL);
        _exit(127);
    }
    /* Each request on a connection of its own: libcurl doesn't keep one that the server closed, or that broke. */
    double until = now() + 20;
    int    status = -1;
    while (now() < until) {
        if (waitpid(pid, &status, WNOHANG) == pid) break;
        status          = -1;
        struct pollfd p = {listener, POLLIN, 0};
        if (poll(&p, 1, 50) <= 0) continue;
        int fd = accept(listener, NULL, NULL);
        if (fd < 0) continue;
        char   request[4096];
        size_t have = 0;
        while (have < sizeof request - 1 && now() < until) {
            struct pollfd q = {fd, POLLIN, 0};
            if (poll(&q, 1, 100) <= 0) continue;
            ssize_t n = recv(fd, request + have, sizeof request - 1 - have, 0);
            if (n <= 0) break;
            have += (size_t)n;
            request[have] = '\0';
            if (strstr(request, "\r\n\r\n") != NULL) break;
        }
        request[have] = '\0';
        for (size_t i = 0; i < sizeof FAKE / sizeof FAKE[0]; i++) {
            size_t path = strlen(FAKE[i].path);
            if (strncmp(request + 4, FAKE[i].path, path) != 0 || request[4 + path] != ' ') continue;
            if (FAKE[i].answer != NULL) send_all(fd, FAKE[i].answer, FAKE[i].length ? FAKE[i].length : strlen(FAKE[i].answer));
        }
        close(fd);
    }
    if (status == -1) {
        kill(pid, SIGKILL);
        waitpid(pid, &status, 0);
    }
    close(listener);
    char  text[4096] = "";
    FILE* out        = fopen(out_path, "r");
    if (out != NULL) {
        size_t n = fread(text, 1, sizeof text - 1, out);
        text[n]  = '\0';
        fclose(out);
    }
    char port_text[16];
    snprintf(port_text, sizeof port_text, ":%d", port);
    static const char* wanted[] = {
        "/twice 200 {\"set-cookie\": \"a=1, b=2\", \"x-case\": \"one\", \"content-length\": \"2\"} ok\n",
        "/gzip 200 {\"content-encoding\": \"gzip\", \"content-length\": \"31\"} hello, gzip\n",
        "/close Err 127.0.0.1:PORT closed the connection without an answer\n",
        "/garbage Err BASE/garbage gave an answer that isn't HTTP\n",
        "/weird Err BASE/weird gave an answer that isn't HTTP\n",
        "/short Err 127.0.0.1:PORT closed the connection before the whole answer came\n",
    };
    /* the port is the same in every run of the test after this */
    for (char* at = strstr(text, port_text); at != NULL; at = strstr(at, port_text)) {
        memmove(at + 5, at + strlen(port_text), strlen(at + strlen(port_text)) + 1);
        memcpy(at, ":PORT", 5);
    }
    for (size_t i = 0; i < sizeof wanted / sizeof wanted[0]; i++) check(strstr(text, wanted[i]) != NULL, "the client gets %s", wanted[i]);
    check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "the client ends well:\n%s", text);
    printf("%s", text);
}

static void ctrl_c(const char* solv) {
    /* With an idle connection and one whose answer takes a while, Ctrl-C lets the answer finish. */
    Server server;
    if (!start_server(solv, &server, NULL)) {
        check(false, "the server for Ctrl-C starts");
        return;
    }
    int idle = connect_to(server.port);
    send_text(idle, "GET / HTTP/1.1\r\nHost: x\r\n\r\n");
    Got first = receive(idle, 1, 5);
    free(first.text);
    int busy = connect_to(server.port);
    send_text(busy, "GET /slow HTTP/1.1\r\nHost: x\r\n\r\n");
    int big = connect_to(server.port); /* 4 MB, which waits for this to read it */
    send_text(big, "GET /big HTTP/1.1\r\nHost: x\r\n\r\n");
    usleep(300000);
    double started = now();
    kill(server.pid, SIGINT);
    check(closes(idle, 2), "Ctrl-C closes an idle connection");
    Got whole = receive(big, 1, 5);
    check(whole.length > 4194304 && strstr(whole.text, "Content-Length: 4194304\r\n") != NULL &&
              memcmp(whole.text + whole.length - 16, "0123456789abcdef", 16) == 0,
          "an answer that is being sent is sent whole: %zu bytes", whole.length);
    free(whole.text);
    Got answer = receive(busy, 1, 5);
    check(strstr(answer.text, "\r\n\r\nslow") != NULL && strstr(answer.text, "Connection: close") != NULL,
          "an answer that has begun is given, and closes: %s", answer.text);
    free(answer.text);
    close(idle);
    close(busy);
    close(big);
    char out[4096];
    int  status = stop_server(&server, 5, out, sizeof out);
    check(status >= 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0, "after Ctrl-C the program ends well, not %d", status);
    check(strstr(out, "Result.Ok(Nil)") != NULL, "and serve gives Ok: %s", out);
    check(now() - started < 2, "soon, in %.2f s", now() - started);

    /* A second Ctrl-C ends it at once, even while a handler sleeps. */
    if (!start_server(solv, &server, NULL)) {
        check(false, "the server for two Ctrl-C starts");
        return;
    }
    int sleeper = connect_to(server.port);
    send_text(sleeper, "GET /sleep HTTP/1.1\r\nHost: x\r\n\r\n");
    usleep(100000);
    kill(server.pid, SIGINT);
    usleep(100000);
    kill(server.pid, SIGINT);
    status = stop_server(&server, 3, out, sizeof out);
    check(status >= 0 && WIFSIGNALED(status) && WTERMSIG(status) == SIGINT, "a second Ctrl-C ends it, not %d", status);
    close(sleeper);

    /* Also when the program listens but doesn't serve, so that the first one stops nothing. */
    if (!start_server(solv, &server, "busy")) {
        check(false, "the busy server starts");
        return;
    }
    kill(server.pid, SIGINT);
    usleep(200000);
    kill(server.pid, SIGINT);
    status = stop_server(&server, 3, out, sizeof out);
    check(status >= 0 && WIFSIGNALED(status) && WTERMSIG(status) == SIGINT, "a second Ctrl-C ends a busy one, not %d", status);
}

int main(int argc, char** argv) {
    if (argc != 2) {
        fprintf(stderr, "Usage: http_test <path-to-solv>\n");
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    const char* base = getenv("TMPDIR");
    snprintf(folder, sizeof folder, "%s/solv_http_XXXXXX", base != NULL && base[0] != '\0' ? base : "/tmp");
    if (mkdtemp(folder) == NULL) {
        perror("mkdtemp");
        return 2;
    }
    Server server;
    if (!start_server(argv[1], &server, NULL)) {
        fprintf(stderr, "FAIL the server doesn't start\n");
        return 1;
    }
    bad_requests(server.port);
    keep_alive(server.port);
    pieces_and_slow_clients(server.port);
    many_at_once(server.port);
    twice(server.port);
    kill(server.pid, SIGINT);
    char out[4096];
    stop_server(&server, 5, out, sizeof out);
    FILE* err = fopen(server.err_path, "r");
    if (err != NULL) {
        char line[1000];
        bool empty = true;
        while (fgets(line, sizeof line, err) != NULL) {
            empty = false;
            fprintf(stderr, "server stderr: %s", line);
        }
        fclose(err);
        check(empty, "the server printed no error");
    }
    ctrl_c(argv[1]);
    fake_server(argv[1]);

    char command[700];
    snprintf(command, sizeof command, "rm -rf '%s'", folder);
    if (system(command) != 0) fprintf(stderr, "could not remove %s\n", folder);
    printf("%d checks, %d failed\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
