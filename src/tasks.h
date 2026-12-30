#ifndef SOLV_TASKS_H
#define SOLV_TASKS_H

#include "common.h"
#include "events.h"
#include "vm.h"

/*
 * Tasks: functions that run next to each other on one thread, taking turns. The whole
 * program is the main task. A task gives the turn to the others only where it waits: for
 * another task, on a channel, for time.sleep or system.ask, and after TURN_LENGTH jumps back
 * in loops and calls, so that a busy loop can't keep them out.
 *
 * The one that runs has its values on the VM's stack and its calls in the VM's frames, as
 * any program without tasks does. Each of the others keeps a copy of its own, which goes back
 * to the same place when it runs again. So nothing in the loop of the VM changes, and the
 * places in the stack that frames and open upvalues point at stay right. While a task doesn't
 * run, its open upvalues point at its copy, so that the closures of other tasks share them.
 *
 * Nothing of this exists before a program uses std.tasks, see VM.tasks.
 */

/* How many jumps back and calls a task can make before the others get a turn. */
#define TURN_LENGTH 1000

typedef enum {
    TASK_RUNNING,
    TASK_READY,   /* waits for its turn */
    TASK_WAITING, /* for something in WaitKind */
    TASK_IDLE,    /* only the main task, between the lines of the REPL */
    TASK_DONE,
    TASK_FAILED,  /* with a runtime error */
} TaskState;

typedef enum {
    WAITS_FOR_TASK,
    WAITS_TO_SEND,
    WAITS_TO_RECEIVE,
    WAITS_TO_SLEEP,
    WAITS_FOR_INPUT,
    WAITS_FOR_FILE,   /* a socket, see tasks_wait_file() */
    WAITS_FOR_SOURCE, /* see Source */
} WaitKind;

/* What a task that waited does when it goes on. */
typedef enum {
    RESUME_PUSH,  /* a function in C has stopped: its result is `delivered` */
    RESUME_RETRY, /* the instruction runs again, and finds `delivered` if it has to */
    RESUME_LINE,  /* system.ask has stopped: `taking` gives its result, as now there is a line */
    RESUME_ERROR, /* stops with the runtime error `delivered`, a string */
} Resume;

typedef struct ObjTask ObjTask;

/* Why a task that waits for a file has its turn, see tasks_wait_file(). */
typedef enum {
    FILE_READY,     /* the file can be read or written, or has an error */
    FILE_TIMED_OUT,
    FILE_CLOSED,    /* by another task */
    FILE_STOPPED,   /* by Ctrl-C, see tasks_stop_files() */
} FileEvent;

/*
 * Tries again what a task waits to do with a file. Returns true with `result` when that is
 * done, or false if it has to wait more, which it can't after FILE_TIMED_OUT or FILE_CLOSED.
 * It must not run code of Solv, and can make only the object of its result.
 */
typedef bool (*FileAttempt)(VM* vm, ObjTask* task, FileEvent event, Value* result);

/* Makes the value of the next line of input. Returns false after an error. */
typedef bool (*LineTaker)(VM* vm, Value* result);

/* Tasks in the order they came. A task is in at most one queue. */
typedef struct {
    ObjTask* first;
    ObjTask* last;
} TaskQueue;

struct ObjTask {
    struct Obj  obj;
    int         number; /* 0 for the main task, then in the order they started */
    int         line;   /* where it was started, for messages */
    ObjString*  path;   /* of that file, or NULL for the main one */
    TaskState   state;
    /* While it doesn't run: what it has on the stack, its calls and its open upvalues */
    Value*      stack;
    int         stack_count;
    int         stack_capacity;
    CallFrame*  frames;
    int         frame_count;
    int         frame_capacity;
    ObjUpvalue* open_upvalues;
    /* While it waits */
    WaitKind    waits;
    Obj*        waits_on;  /* the task or channel, or NULL */
    Value       sending;   /* WAITS_TO_SEND: the value */
    Value       received;  /* what tasks_receive() got, until tasks_take_received() */
    double      wakes_at;  /* WAITS_TO_SLEEP: in seconds of a clock that only goes forward */
    unsigned    sleep_order;
    LineTaker   taking;    /* WAITS_FOR_INPUT */
    int         fd;        /* WAITS_FOR_FILE: the file, and what is waited for */
    bool        to_write;
    bool        stops;     /* whether tasks_stop_files() wakes it */
    double      deadline;  /* when it times out, on the clock of wakes_at, or below 0 for never */
    FileAttempt attempt;
    size_t      progress;  /* for `attempt`, which keeps its value in `sending` */
    Resume      resume;
    Value       delivered;
    bool        has_delivery;
    ObjTask*    next;      /* in the queue that it is in */
    TaskQueue   waiters;   /* the tasks that wait for this one */
    /* After it has ended */
    Value       result;
    char*       error;        /* if it failed: what the runtime error says, with the stack trace */
    size_t      error_length;
    FILE*       error_file;   /* where that is written while it runs, or NULL */
    bool        is_waited_for; /* whether some task has got the error, so that it isn't printed at the end */
};

typedef struct {
    struct Obj obj;
    int        capacity;  /* how many values it holds before send waits */
    Value*     values;    /* a ring, from `first` */
    int        first;
    int        count;
    int        size;      /* of `values`, which grows up to the capacity */
    bool       is_closed;
    TaskQueue  receivers;
    TaskQueue  senders;
} ObjChannel;

#define IS_TASK(value)    is_obj_type(value, OBJ_TASK)
#define AS_TASK(value)    ((ObjTask*)AS_OBJ(value))
#define IS_CHANNEL(value) is_obj_type(value, OBJ_CHANNEL)
#define AS_CHANNEL(value) ((ObjChannel*)AS_OBJ(value))

/* ── For the VM ── */

/*
 * At a jump back or a call, once in TURN_LENGTH. Returns whether the current task has to give
 * the turn to another one. Then vm_run() returns, with VM.switching set.
 */
bool tasks_turn_over(VM* vm);

/*
 * After the main task's script stopped, because it ended, failed or gave the turn away:
 * runs the tasks until it has ended or failed, and returns that result. It is on the VM's
 * stack then, as it would be without tasks.
 */
Result tasks_run_main(VM* vm, Result result);

/*
 * At the end of the program: runs all tasks until they have ended, then prints the errors of
 * those that failed and that nothing has waited for. Returns `result`, or a runtime error if
 * one of these failed or all wait for each other.
 */
Result tasks_end(VM* vm, Result result);

/* What OP_FOR_NEXT finds in a channel. */
typedef enum { NEXT_VALUE, NEXT_END, NEXT_WAITS } NextResult;
NextResult tasks_next(VM* vm, ObjChannel* channel, Value* value);

/* Where a runtime error is written: stderr, but for a task other than the main one its own text. */
FILE* tasks_error_file(VM* vm);

void tasks_free(VM* vm);

/* ── For the REPL and std.system.ask ── */

/*
 * Reads standard input until it has a whole line, or its end, and runs the tasks meanwhile.
 * Then input_take_line() gives it.
 */
void tasks_wait_for_line(VM* vm);

/*
 * The line for system.ask: in `result` if there is one already, or nil at the end of the input.
 * Otherwise the current task waits for it, and this returns false with VM.switching set.
 * `take` makes the string, or reports an error.
 */
bool tasks_ask(VM* vm, LineTaker take, Value* result);

/* time.sleep: the current task waits. Returns false with VM.switching set. */
bool tasks_sleep(VM* vm, double seconds);

/* ── For sockets and the HTTP client ── */

/*
 * The current task waits until `fd` can be written, or read, or `timeout` seconds have passed
 * (never below 0), and then attempt() tries what it is for. `keep` is for attempt(), in `sending`,
 * and `progress` starts at 0. Returns false with VM.switching set. This starts the tasks.
 */
bool tasks_wait_file(VM* vm, int fd, bool to_write, double timeout, bool stops, FileAttempt attempt, Value keep);

/* Before `fd` is closed: the tasks that wait for it have their turn with FILE_CLOSED. */
void tasks_file_closed(VM* vm, int fd);

/* Those that wait for a file and can be stopped have their turn with FILE_STOPPED. */
void tasks_stop_files(VM* vm);

/*
 * Something else that tasks wait for, which has files of its own, such as the HTTP client. Each
 * wait for files takes those in. After that, ready() is called with them, and also when the
 * time of timeout() has come. That can wake tasks with tasks_wake().
 */
typedef struct Source Source;
struct Source {
    int    (*count)(Source* self);                 /* of its files */
    void   (*watches)(Source* self, Watch* into);  /* puts that many in */
    double (*timeout)(Source* self);               /* seconds until it needs a turn, or below 0 for none */
    void   (*ready)(VM* vm, Source* self, const Watch* watches);
    bool   (*busy)(Source* self);                  /* whether it will still wake a task */
    void   (*free)(Source* self);                  /* at the end of the program */
    Source* next;
};

/* Adds a source. This starts the tasks. */
void tasks_add_source(VM* vm, Source* source);

/* The task that runs. This starts the tasks. */
ObjTask* tasks_current(VM* vm);

/* The current task waits until tasks_wake() wakes it. `keep` stays in `sending`. Returns false with VM.switching set. */
bool tasks_wait_source(VM* vm, Value keep);

/* A task that waits for a source goes on, and the function in C that it waited in gives `value`. */
void tasks_wake(VM* vm, ObjTask* task, Value value);

/* ── For the garbage collector and print ── */

struct Tasks;
void tasks_mark(Heap* heap, struct Tasks* tasks);
void tasks_mark_object(Heap* heap, Obj* object); /* a task or a channel */
void tasks_free_object(Heap* heap, Obj* object); /* the same */

/* ── std.tasks, see library_tasks.c ── */

ObjTask*    tasks_spawn(VM* vm, Value function);
ObjChannel* tasks_new_channel(VM* vm, int capacity);
/*
 * After the function that started the tasks: whether it can return `result` as always. If not,
 * the program goes on from it with the copy of the VM's loop that lets tasks take turns.
 */
bool tasks_go_on(VM* vm, Value result);
/* These return false after an error, or with VM.switching set when the current task waits. */
bool tasks_finished(VM* vm, ObjTask* task, Value* result); /* the error as a string, or nil */
bool tasks_send(VM* vm, ObjChannel* channel, Value value);
/*
 * `result` is true when a value came, and it is then in the current task's `received`, which
 * tasks_take_received() gives. False when the channel is closed and empty, so that a nil
 * that was sent on a Channel<T?> isn't taken for the end.
 */
bool tasks_receive(VM* vm, ObjChannel* channel, Value* result);
Value tasks_take_received(VM* vm);
bool tasks_close(VM* vm, ObjChannel* channel);

#endif /* SOLV_TASKS_H */
