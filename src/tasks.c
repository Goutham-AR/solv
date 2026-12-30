#define _POSIX_C_SOURCE 200809L /* for clock_gettime() and open_memstream() */
#include "tasks.h"
#include "events.h"
#include "heap.h"
#include "input.h"
#include "memory.h"
#include "object.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* Everything about the tasks of a program, from the first use of std.tasks on. */
struct Tasks {
    ObjTask*     current; /* the one that runs, or NULL while the REPL or the end of the program waits */
    ObjTask*     main;    /* the program, or the line of the REPL */
    TaskQueue    ready;
    ObjTask**    live;    /* every task that hasn't ended, the main one too */
    int          live_count;
    int          live_capacity;
    ObjTask**    failed;  /* those that failed, in the order they started, for the end of the program */
    int          failed_count;
    int          failed_capacity;
    ObjTask**    sleepers; /* a heap, the first to wake on top */
    int          sleeper_count;
    int          sleeper_capacity;
    unsigned     sleep_order; /* so that those that wake at the same time do it in the order they slept */
    TaskQueue    readers;     /* wait for a line of standard input */
    bool         line_taken;  /* a reader got the turn, and the next line is for it */
    ObjFunction* trampoline_code;
    ObjClosure*  trampoline;  /* calls the function of a task, see start() */
    int          numbers;     /* tasks started so far */
    bool         stopped;     /* all waited for each other, so none runs any longer */
    bool         entering;    /* they have just started, and vm_run() hasn't switched to its copy for tasks yet */
    Events       events;
    ObjTask**    files;       /* those that wait for a file, in the order they began to */
    int          file_count;
    int          file_capacity;
    Source*      sources;
    Watch*       watches;     /* room for those of one wait */
    int          watch_capacity;
};

typedef struct Tasks Tasks;

/* ── Queues ── */

static void enqueue(TaskQueue* queue, ObjTask* task) {
    task->next = NULL;
    if (queue->last == NULL) queue->first = task;
    else                     queue->last->next = task;
    queue->last = task;
}

static ObjTask* dequeue(TaskQueue* queue) {
    ObjTask* task = queue->first;
    if (task == NULL) return NULL;
    queue->first = task->next;
    if (queue->first == NULL) queue->last = NULL;
    task->next = NULL;
    return task;
}

static void unlink_from(TaskQueue* queue, ObjTask* task) {
    ObjTask* before = NULL;
    for (ObjTask* t = queue->first; t != NULL; before = t, t = t->next) {
        if (t != task) continue;
        if (before == NULL) queue->first = t->next;
        else                before->next = t->next;
        if (queue->last == t) queue->last = before;
        t->next = NULL;
        return;
    }
}

/* ── Arrays of tasks ── */

static void add_task(Heap* heap, ObjTask*** items, int* count, int* capacity, ObjTask* task) {
    if (*count == *capacity) {
        int old   = *capacity;
        *capacity = GROW_CAPACITY(old);
        *items    = GROW_ARRAY(heap, ObjTask*, *items, old, *capacity);
    }
    (*items)[(*count)++] = task;
}

static void remove_live(Tasks* t, ObjTask* task) {
    for (int i = 0; i < t->live_count; i++) {
        if (t->live[i] != task) continue;
        memmove(&t->live[i], &t->live[i + 1], sizeof(ObjTask*) * (size_t)(t->live_count - i - 1));
        t->live_count--;
        return;
    }
}

/* ── Time ── */

static double clock_now(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)now.tv_sec + (double)now.tv_nsec / 1e9;
}

static bool wakes_before(const ObjTask* a, const ObjTask* b) {
    if (a->wakes_at != b->wakes_at) return a->wakes_at < b->wakes_at;
    return a->sleep_order < b->sleep_order;
}

static void add_sleeper(Heap* heap, Tasks* t, ObjTask* task) {
    task->sleep_order = t->sleep_order++;
    add_task(heap, &t->sleepers, &t->sleeper_count, &t->sleeper_capacity, task);
    int i = t->sleeper_count - 1;
    while (i > 0 && wakes_before(t->sleepers[i], t->sleepers[(i - 1) / 2])) {
        ObjTask* swap               = t->sleepers[i];
        t->sleepers[i]              = t->sleepers[(i - 1) / 2];
        t->sleepers[(i - 1) / 2]    = swap;
        i                           = (i - 1) / 2;
    }
}

static ObjTask* take_sleeper(Tasks* t) {
    ObjTask* first = t->sleepers[0];
    t->sleepers[0] = t->sleepers[--t->sleeper_count];
    int i = 0;
    while (true) {
        int least = i;
        int left = 2 * i + 1, right = 2 * i + 2;
        if (left < t->sleeper_count && wakes_before(t->sleepers[left], t->sleepers[least]))   least = left;
        if (right < t->sleeper_count && wakes_before(t->sleepers[right], t->sleepers[least])) least = right;
        if (least == i) break;
        ObjTask* swap     = t->sleepers[i];
        t->sleepers[i]    = t->sleepers[least];
        t->sleepers[least] = swap;
        i                 = least;
    }
    return first;
}

/* ── Waking ── */

static void make_ready(Tasks* t, ObjTask* task) {
    task->state = TASK_READY;
    enqueue(&t->ready, task);
}

/* The same, but it runs before all others that are ready. */
static void make_ready_first(Tasks* t, ObjTask* task) {
    task->state = TASK_READY;
    task->next  = t->ready.first;
    t->ready.first = task;
    if (t->ready.last == NULL) t->ready.last = task;
}

/* Wakes `task` with a value, which a function in C gives as its result, or OP_FOR_NEXT finds. */
static void deliver(Tasks* t, ObjTask* task, Value value) {
    task->delivered    = value;
    task->has_delivery = true;
    make_ready(t, task);
}

/* Wakes a task that waits to receive: with true and the value, or with false when the channel is closed. */
static void deliver_received(Tasks* t, ObjTask* receiver, Value value, bool came) {
    receiver->received = value;
    deliver(t, receiver, BOOL_VAL(came));
}

static void wake_sleepers(Tasks* t) {
    if (t->sleeper_count == 0) return;
    double now = clock_now();
    while (t->sleeper_count > 0 && t->sleepers[0]->wakes_at <= now) deliver(t, take_sleeper(t), NIL_VAL);
}

/* Gives the next line to the first task that waits for one. Only one gets it at a time. */
static void serve_readers(Tasks* t) {
    if (t->line_taken || t->readers.first == NULL || !input_has_line()) return;
    t->line_taken = true;
    make_ready(t, dequeue(&t->readers));
}

/* ── Switching ── */

static Tasks* tasks_of(VM* vm) { return vm->tasks; }

/* Moves the stack, the calls and the open upvalues of the VM to `task`, which stops for now. */
static void suspend(VM* vm, ObjTask* task) {
    Heap* heap  = &vm->heap;
    int   count = (int)(vm->stack_top - vm->stack);
    if (count > task->stack_capacity) {
        task->stack          = GROW_ARRAY(heap, Value, task->stack, task->stack_capacity, count);
        task->stack_capacity = count;
    }
    if (vm->frame_count > task->frame_capacity) {
        task->frames         = GROW_ARRAY(heap, CallFrame, task->frames, task->frame_capacity, vm->frame_count);
        task->frame_capacity = vm->frame_count;
    }
    memcpy(task->stack, vm->stack, sizeof(Value) * (size_t)count);
    memcpy(task->frames, vm->frames, sizeof(CallFrame) * (size_t)vm->frame_count);
    task->stack_count = count;
    task->frame_count = vm->frame_count;
    /* The closures of other tasks now find these variables in the copy. */
    for (ObjUpvalue* upvalue = vm->open_upvalues; upvalue != NULL; upvalue = upvalue->next_open)
        upvalue->location = task->stack + (upvalue->location - vm->stack);
    task->open_upvalues = vm->open_upvalues;
    vm->stack_top       = vm->stack;
    vm->frame_count     = 0;
    vm->open_upvalues   = NULL;
}

/* The opposite of suspend(). The frames point into the VM's stack, which is where it all goes back. */
static void restore(VM* vm, ObjTask* task) {
    memcpy(vm->stack, task->stack, sizeof(Value) * (size_t)task->stack_count);
    memcpy(vm->frames, task->frames, sizeof(CallFrame) * (size_t)task->frame_count);
    vm->stack_top   = vm->stack + task->stack_count;
    vm->frame_count = task->frame_count;
    for (ObjUpvalue* upvalue = task->open_upvalues; upvalue != NULL; upvalue = upvalue->next_open)
        upvalue->location = vm->stack + (upvalue->location - task->stack);
    vm->open_upvalues   = task->open_upvalues;
    task->open_upvalues = NULL;
    task->stack_count   = 0; /* so that a garbage collection doesn't look at the old copy */
    task->frame_count   = 0;
}

/* The text of the runtime error that ended a task, from its own file. */
static void close_error_file(ObjTask* task) {
    if (task->error_file == NULL) return;
    fclose(task->error_file);
    task->error_file = NULL;
}

/* After the function of a task other than the main one has returned or failed. */
static void finish(VM* vm, ObjTask* task, Result result) {
    Tasks* t = tasks_of(vm);
    if (result == RESULT_OK) {
        task->state  = TASK_DONE;
        task->result = vm->returned;
    } else {
        task->state = TASK_FAILED;
        close_error_file(task);
        if (task->error == NULL) { /* it couldn't be written, see tasks_error_file() */
            task->error        = strdup("a runtime error\n");
            task->error_length = task->error != NULL ? strlen(task->error) : 0;
        }
        add_task(&vm->heap, &t->failed, &t->failed_count, &t->failed_capacity, task);
    }
    vm->returned = NIL_VAL;
    vm_clear_stack(vm);
    remove_live(t, task);
    while (task->waiters.first != NULL) {
        ObjTask* waiter = dequeue(&task->waiters);
        /* Its first line, the message without the stack trace. */
        Value error = NIL_VAL;
        if (task->state == TASK_FAILED) {
            size_t length = strcspn(task->error, "\n");
            error         = OBJ_VAL(copy_string(&vm->heap, task->error, (int)length));
            task->is_waited_for = true;
        }
        deliver(t, waiter, error);
    }
}

/* Sets the task that ran aside after vm_run() returned. Returns true if it was the main one and it has ended. */
static bool settle(VM* vm, Result result) {
    Tasks*   t    = tasks_of(vm);
    ObjTask* task = t->current;
    if (vm->switching) {
        vm->switching = false;
        suspend(vm, task);
        t->current = NULL;
        return false;
    }
    if (task == t->main) return true;
    finish(vm, task, result);
    t->current = NULL;
    return false;
}

/* Lets `task` go on where it stopped, and returns what vm_run() gives. */
static Result resume(VM* vm, ObjTask* task) {
    Tasks* t     = tasks_of(vm);
    t->current   = task;
    task->state  = TASK_RUNNING;
    restore(vm, task);
    Resume how   = task->resume;
    task->resume = RESUME_PUSH;
    switch (how) {
    case RESUME_PUSH:
        if (task->has_delivery) {
            task->has_delivery = false;
            vm_keep(vm, task->delivered); /* where the function in C had its function and arguments */
            task->delivered = NIL_VAL;
        }
        break;
    case RESUME_RETRY:
        break;
    case RESUME_LINE: {
        t->line_taken = false;
        Value line;
        if (!task->taking(vm, &line)) return RESULT_RUNTIME_ERROR;
        vm_keep(vm, line);
        break;
    }
    case RESUME_ERROR: {
        Value message      = task->delivered;
        task->delivered    = NIL_VAL;
        task->has_delivery = false;
        vm_error(vm, "%s", AS_CSTRING(message));
        return RESULT_RUNTIME_ERROR;
    }
    }
    return vm_run(vm);
}

/* ── Waiting ── */

/* `timeout` or `seconds`, whichever is less, where below 0 is never. */
static double sooner(double timeout, double seconds) {
    if (seconds < 0) return timeout;
    return timeout < 0 || seconds < timeout ? seconds : timeout;
}

/* The seconds until `at`, and 0 if it has passed. */
static double until(double at, double now) { return at > now ? at - now : 0; }

/* Room for `count` watches. Returns false without memory. */
static bool watch_room(Tasks* t, int count) {
    if (count <= t->watch_capacity) return true;
    int capacity = t->watch_capacity < 8 ? 8 : t->watch_capacity;
    while (capacity < count) capacity *= 2;
    Watch* watches = realloc(t->watches, sizeof(Watch) * (size_t)capacity);
    if (watches == NULL) return false;
    t->watches        = watches;
    t->watch_capacity = capacity;
    return true;
}

/* Takes the task at `i` out of those that wait for files, and wakes it with `result`. */
static void file_done(Tasks* t, int i, Value result) {
    ObjTask* task = t->files[i];
    memmove(&t->files[i], &t->files[i + 1], sizeof(ObjTask*) * (size_t)(t->file_count - i - 1));
    t->file_count--;
    task->attempt  = NULL;
    task->sending  = NIL_VAL;
    task->deadline = -1;
    deliver(t, task, result);
}

/* Gives each task that waits for a file its turn with `event`, if `applies` says so for it. */
static void file_events(VM* vm, FileEvent event, bool (*applies)(const ObjTask* task, const void* about), const void* about) {
    Tasks* t = tasks_of(vm);
    for (int i = 0; i < t->file_count;) {
        ObjTask* task = t->files[i];
        Value    result;
        if (applies(task, about) && task->attempt(vm, task, event, &result)) file_done(t, i, result);
        else                                                                i++;
    }
}

/*
 * Waits for what can wake a task: standard input, files, sources and time. Without `block`,
 * only looks. `want_input` is for the REPL, which waits for its next line.
 */
static void wait_for_events(VM* vm, bool want_input, bool block) {
    Tasks* t       = tasks_of(vm);
    double timeout = block ? -1 : 0;
    double now     = 0;
    if (block && (t->sleeper_count > 0 || t->file_count > 0)) now = clock_now();
    if (t->sleeper_count > 0 && block) timeout = sooner(timeout, until(t->sleepers[0]->wakes_at, now));
    for (int i = 0; i < t->file_count && block; i++) {
        if (t->files[i]->deadline >= 0) timeout = sooner(timeout, until(t->files[i]->deadline, now));
    }
    for (Source* source = t->sources; source != NULL && block; source = source->next)
        timeout = sooner(timeout, source->timeout(source));

    bool read_input = want_input || (t->readers.first != NULL && !t->line_taken && !input_has_line());
    int  count      = (read_input ? 1 : 0) + t->file_count;
    for (Source* source = t->sources; source != NULL; source = source->next) count += source->count(source);
    if (count == 0 && timeout < 0) return; /* nothing would end the wait */
    if (timeout != 0) fflush(stdout); /* what was printed shows while it waits */

    Watch  input   = {.fd = 0, .to_read = true};
    Watch* watches = &input;
    if (count > 1 || !read_input) {
        if (!watch_room(t, count)) count = 0; /* then it only waits for the time */
        watches = t->watches;
    }
    int n = 0;
    if (read_input && count > 0) watches[n++] = input;
    int files = n;
    for (int i = 0; i < t->file_count && n < count; i++) {
        const ObjTask* task = t->files[i];
        watches[n++] = (Watch){.fd = task->fd, .to_read = !task->to_write, .to_write = task->to_write, .is_socket = true};
    }
    int from_sources = n;
    for (Source* source = t->sources; source != NULL && n < count; source = source->next) {
        source->watches(source, &watches[n]);
        n += source->count(source);
    }
    events_wait(&t->events, watches, n, timeout);

    if (read_input && n > 0 && watches[0].is_ready) input_read();
    /* The files: those that are ready, and those whose time is up. They keep their order. */
    int placed = from_sources - files; /* the first ones, unless there was no memory for all */
    if (t->file_count > 0) now = clock_now();
    int kept = 0;
    for (int i = 0; i < t->file_count; i++) {
        ObjTask* task = t->files[i];
        Value    result;
        bool     done = i < placed && watches[files + i].is_ready && task->attempt(vm, task, FILE_READY, &result);
        if (!done && task->deadline >= 0 && task->deadline <= now) done = task->attempt(vm, task, FILE_TIMED_OUT, &result);
        if (!done) {
            t->files[kept++] = task;
            continue;
        }
        task->attempt  = NULL;
        task->sending  = NIL_VAL;
        task->deadline = -1;
        deliver(t, task, result);
    }
    t->file_count = kept;
    int at = from_sources;
    for (Source* source = t->sources; source != NULL; source = source->next) {
        int own = source->count(source);
        source->ready(vm, source, at + own <= n ? &watches[at] : NULL);
        at += own;
    }
    wake_sleepers(t);
    serve_readers(t);
}

/*
 * The next task to run, after waiting for one if none is ready. NULL if none can be woken,
 * as when all wait for each other. `want_input` is for the REPL, which waits for its next line.
 */
static ObjTask* next_ready(VM* vm, bool want_input) {
    Tasks* t = tasks_of(vm);
    while (true) {
        wake_sleepers(t);
        serve_readers(t);
        if (t->ready.first != NULL) return dequeue(&t->ready);
        bool can_wake = t->sleeper_count > 0 || t->line_taken || (t->readers.first != NULL) || t->file_count > 0;
        for (Source* source = t->sources; source != NULL && !can_wake; source = source->next) can_wake = source->busy(source);
        if (!can_wake && !want_input) return NULL;
        if (want_input && t->readers.first == NULL && !t->line_taken && input_has_line()) return NULL;
        wait_for_events(vm, want_input, true);
    }
}

/* The line where a task stopped: of the innermost call outside the standard library. */
static int line_of(const CallFrame* frames, int count, ObjString** path) {
    for (int i = count - 1; i >= 0; i--) {
        const ObjFunction* function = frames[i].closure->function;
        if (function->in_library) continue;
        *path = function->path;
        return function->bytecode.lines[frames[i].ip - function->bytecode.code - 1];
    }
    *path = NULL;
    return 0;
}

static void print_where(FILE* out, int line, const ObjString* path) {
    fprintf(out, "line %d", line);
    if (path != NULL) fprintf(out, " of %s", path->chars);
}

static void print_task(FILE* out, const Tasks* t, const ObjTask* task) {
    if (task == t->main) {
        fprintf(out, "the main task");
        return;
    }
    fprintf(out, "task %d (started at ", task->number);
    print_where(out, task->line, task->path);
    fprintf(out, ")");
}

/* The runtime error when every task waits for another one, or on a channel that no task uses. */
static void all_wait_error(VM* vm) {
    Tasks* t = tasks_of(vm);
    fprintf(stderr, "Every task waits, and nothing can wake them:\n");
    for (int i = 0; i < t->live_count; i++) {
        const ObjTask* task = t->live[i];
        if (task->state != TASK_WAITING) continue;
        ObjString* path;
        int        line = line_of(task->frames, task->frame_count, &path);
        fprintf(stderr, "  ");
        print_task(stderr, t, task);
        fprintf(stderr, " waits at ");
        print_where(stderr, line, path);
        switch (task->waits) {
        case WAITS_FOR_TASK:
            fprintf(stderr, " for ");
            print_task(stderr, t, (const ObjTask*)task->waits_on);
            break;
        case WAITS_TO_SEND:    fprintf(stderr, " to send on a channel"); break;
        case WAITS_TO_RECEIVE: fprintf(stderr, " to receive from a channel"); break;
        case WAITS_TO_SLEEP:   fprintf(stderr, " in time.sleep"); break;
        case WAITS_FOR_INPUT:  fprintf(stderr, " for input"); break;
        case WAITS_FOR_FILE:   fprintf(stderr, " for a connection"); break; /* never, as it can wake */
        case WAITS_FOR_SOURCE: fprintf(stderr, " for an answer"); break;
        }
        fprintf(stderr, "\n");
    }
}

/* Takes a task that waits out of what it waits on, as it will never go on. */
static void stop_waiting(Tasks* t, ObjTask* task) {
    switch (task->waits) {
    case WAITS_FOR_TASK:   unlink_from(&((ObjTask*)task->waits_on)->waiters, task); break;
    case WAITS_TO_SEND:    unlink_from(&((ObjChannel*)task->waits_on)->senders, task); break;
    case WAITS_TO_RECEIVE: unlink_from(&((ObjChannel*)task->waits_on)->receivers, task); break;
    case WAITS_FOR_INPUT:  unlink_from(&t->readers, task); break;
    case WAITS_TO_SLEEP:   break; /* never, as a sleeper wakes */
    case WAITS_FOR_FILE:   break; /* never, as the file can wake it */
    case WAITS_FOR_SOURCE: break;
    }
    task->waits_on = NULL;
}

/* ── For the VM ── */

bool tasks_turn_over(VM* vm) {
    Tasks* t = tasks_of(vm);
    if (t == NULL || t->current == NULL) return false;
    bool look = (t->readers.first != NULL && !t->line_taken && !input_has_line()) || t->file_count > 0 || t->sources != NULL;
    if (look) wait_for_events(vm, false, false);
    wake_sleepers(t);
    serve_readers(t);
    if (t->ready.first == NULL) return false;
    ObjTask* task = t->current;
    task->resume  = RESUME_RETRY;
    make_ready(t, task);
    vm->switching = true;
    return true;
}

Result tasks_run_main(VM* vm, Result result) {
    Tasks* t = tasks_of(vm);
    while (!settle(vm, result)) {
        ObjTask* next = next_ready(vm, false);
        if (next == NULL) {
            all_wait_error(vm);
            if (!vm->session.is_repl) t->stopped = true;
            /* Its captured variables go back to the stack, so that the run can close them. */
            ObjTask* main = t->main;
            stop_waiting(t, main);
            t->current  = main;
            main->state = TASK_RUNNING;
            restore(vm, main);
            main->resume       = RESUME_PUSH;
            main->has_delivery = false;
            return RESULT_RUNTIME_ERROR;
        }
        result = resume(vm, next);
    }
    return result;
}

/* Runs the other tasks while the main one doesn't. Returns false if all of them wait for each other. */
static bool run_others(VM* vm, bool want_input) {
    Tasks*   t    = tasks_of(vm);
    ObjTask* next = next_ready(vm, want_input);
    if (next == NULL) return false;
    Result result = resume(vm, next);
    settle(vm, result);
    (void)t;
    return true;
}

static void set_main_aside(Tasks* t) {
    t->main->state = TASK_IDLE;
    t->current     = NULL;
}

static void take_main_back(Tasks* t) {
    t->main->state = TASK_RUNNING;
    t->current     = t->main;
}

Result tasks_end(VM* vm, Result result) {
    Tasks* t = tasks_of(vm);
    if (t == NULL) return result;
    set_main_aside(t);
    while (!t->stopped && t->live_count > 1) { /* the main task is one */
        if (!run_others(vm, false)) {
            all_wait_error(vm);
            t->stopped = true;
        }
    }
    bool failed = t->stopped;
    for (int i = 0; i < t->failed_count; i++) {
        ObjTask* task = t->failed[i];
        if (task->is_waited_for) continue;
        fwrite(task->error, 1, task->error_length, stderr);
        failed = true;
    }
    t->failed_count = 0;
    take_main_back(t);
    return failed ? RESULT_RUNTIME_ERROR : result;
}

NextResult tasks_next(VM* vm, ObjChannel* channel, Value* value) {
    Tasks* t = tasks_of(vm);
    Value got;
    if (t != NULL && t->current->has_delivery) { /* it waited, and here is whether a value came */
        ObjTask* task      = t->current;
        task->has_delivery = false;
        got                = task->delivered;
        task->delivered    = NIL_VAL;
    } else if (!tasks_receive(vm, channel, &got)) {
        if (vm->switching) tasks_of(vm)->current->resume = RESUME_RETRY;
        return NEXT_WAITS;
    }
    if (!AS_BOOL(got)) return NEXT_END;
    *value = tasks_take_received(vm);
    return NEXT_VALUE;
}

FILE* tasks_error_file(VM* vm) {
    Tasks*   t    = tasks_of(vm);
    ObjTask* task = t->current;
    if (task == NULL || task == t->main) return stderr;
    if (task->error_file == NULL) {
        task->error_file = open_memstream(&task->error, &task->error_length);
        if (task->error_file == NULL) return stderr;
    }
    return task->error_file;
}

void tasks_mark(Heap* heap, struct Tasks* t) {
    for (int i = 0; i < t->live_count; i++)   heap_mark_object(heap, (Obj*)t->live[i]);
    for (int i = 0; i < t->failed_count; i++) heap_mark_object(heap, (Obj*)t->failed[i]);
    heap_mark_object(heap, (Obj*)t->trampoline_code);
    heap_mark_object(heap, (Obj*)t->trampoline);
}

void tasks_free(VM* vm) {
    Tasks* t = tasks_of(vm);
    if (t == NULL) return;
    Heap* heap = &vm->heap;
    events_free(&t->events);
    while (t->sources != NULL) {
        Source* source = t->sources;
        t->sources     = source->next;
        source->free(source);
    }
    free(t->watches);
    FREE_ARRAY(heap, ObjTask*, t->files, t->file_capacity);
    FREE_ARRAY(heap, ObjTask*, t->live, t->live_capacity);
    FREE_ARRAY(heap, ObjTask*, t->failed, t->failed_capacity);
    FREE_ARRAY(heap, ObjTask*, t->sleepers, t->sleeper_capacity);
    reallocate(heap, t, sizeof(Tasks), 0);
    vm->tasks = NULL;
    input_free();
}

/* ── Objects ── */

static ObjTask* new_task(VM* vm) {
    Tasks*   t    = tasks_of(vm);
    ObjTask* task = (ObjTask*)heap_allocate_object(&vm->heap, sizeof(ObjTask), OBJ_TASK);
    memset((char*)task + sizeof(Obj), 0, sizeof(ObjTask) - sizeof(Obj));
    task->number    = t != NULL ? t->numbers++ : 0;
    task->state     = TASK_READY;
    task->sending   = NIL_VAL;
    task->received  = NIL_VAL;
    task->delivered = NIL_VAL;
    task->result    = NIL_VAL;
    task->resume    = RESUME_PUSH;
    task->fd        = -1;
    task->deadline  = -1;
    return task;
}

/* Starts the tasks, with the program as the main one. */
static Tasks* start(VM* vm) {
    if (vm->tasks != NULL) return vm->tasks;
    Heap*  heap = &vm->heap;
    Tasks* t    = reallocate(heap, NULL, 0, sizeof(Tasks));
    memset(t, 0, sizeof(Tasks));
    events_init(&t->events);
    vm->tasks = t; /* from here on, a garbage collection marks what it has */

    /* A task runs [trampoline, f]: OP_CALL 0, OP_RETURN, and its result is what f gives. */
    ObjFunction* code  = new_function(heap);
    code->in_library   = true; /* stack traces leave it out */
    t->trampoline_code = code;
    bytecode_write_opcode(heap, &code->bytecode, OP_CALL, 0);
    bytecode_write_byte(heap, &code->bytecode, 0, 0);
    bytecode_write_opcode(heap, &code->bytecode, OP_RETURN, 0);
    t->trampoline = new_closure(heap, code);

    ObjTask* main = new_task(vm);
    main->state   = TASK_RUNNING;
    t->main       = main;
    t->current    = main;
    t->entering   = true;
    add_task(heap, &t->live, &t->live_count, &t->live_capacity, main);
    return t;
}

void tasks_mark_object(Heap* heap, Obj* object) {
    if (object->type == OBJ_CHANNEL) {
        const ObjChannel* channel = (ObjChannel*)object;
        for (int i = 0; i < channel->count; i++) heap_mark_value(heap, channel->values[(channel->first + i) % channel->size]);
        return;
    }
    const ObjTask* task = (ObjTask*)object;
    heap_mark_object(heap, (Obj*)task->path);
    for (int i = 0; i < task->stack_count; i++) heap_mark_value(heap, task->stack[i]);
    for (ObjUpvalue* upvalue = task->open_upvalues; upvalue != NULL; upvalue = upvalue->next_open)
        heap_mark_object(heap, (Obj*)upvalue);
    heap_mark_object(heap, task->waits_on);
    heap_mark_value(heap, task->sending);
    heap_mark_value(heap, task->received);
    heap_mark_value(heap, task->delivered);
    heap_mark_value(heap, task->result);
}

void tasks_free_object(Heap* heap, Obj* object) {
    if (object->type == OBJ_CHANNEL) {
        ObjChannel* channel = (ObjChannel*)object;
        FREE_ARRAY(heap, Value, channel->values, channel->size);
        reallocate(heap, channel, sizeof(ObjChannel), 0);
        return;
    }
    ObjTask* task = (ObjTask*)object;
    FREE_ARRAY(heap, Value, task->stack, task->stack_capacity);
    FREE_ARRAY(heap, CallFrame, task->frames, task->frame_capacity);
    close_error_file(task);
    free(task->error);
    reallocate(heap, task, sizeof(ObjTask), 0);
}

/* ── std.tasks ── */

/* The current task stops until something wakes it. vm_run() then returns, see call_value(). */
static bool wait_for(VM* vm, WaitKind kind, Obj* on) {
    ObjTask* task = tasks_of(vm)->current;
    task->state   = TASK_WAITING;
    task->waits   = kind;
    task->waits_on = on;
    task->resume  = RESUME_PUSH;
    vm->switching = true;
    return false;
}

ObjTask* tasks_spawn(VM* vm, Value function) {
    Tasks*   t    = start(vm);
    ObjTask* task = new_task(vm);
    Heap*    heap = &vm->heap;
    /* Where it was started: the line of the call, outside the standard library */
    task->line = line_of(vm->frames, vm->frame_count, &task->path);
    task->stack          = ALLOCATE(heap, Value, 2);
    task->stack_capacity = 2;
    task->stack[0]       = OBJ_VAL(t->trampoline);
    task->stack[1]       = function;
    task->stack_count    = 2;
    task->frames         = ALLOCATE(heap, CallFrame, 1);
    task->frame_capacity = 1;
    task->frames[0]      = (CallFrame){.closure = t->trampoline, .ip = t->trampoline_code->bytecode.code, .slots = vm->stack};
    task->frame_count    = 1;
    add_task(heap, &t->live, &t->live_count, &t->live_capacity, task);
    make_ready(t, task);
    return task;
}

bool tasks_go_on(VM* vm, Value result) {
    Tasks* t = tasks_of(vm);
    if (!t->entering) return true;
    /* The main task stops, and goes on at once in the copy of vm_run() that takes turns. */
    t->entering = false;
    ObjTask* main = t->current;
    main->resume       = RESUME_PUSH;
    main->delivered    = result;
    main->has_delivery = true;
    make_ready_first(t, main);
    vm->switching = true;
    return false;
}

ObjChannel* tasks_new_channel(VM* vm, int capacity) {
    start(vm);
    ObjChannel* channel = (ObjChannel*)heap_allocate_object(&vm->heap, sizeof(ObjChannel), OBJ_CHANNEL);
    memset((char*)channel + sizeof(Obj), 0, sizeof(ObjChannel) - sizeof(Obj));
    channel->capacity = capacity;
    return channel;
}

bool tasks_finished(VM* vm, ObjTask* task, Value* result) {
    Tasks* t = start(vm);
    if (task == t->current) return vm_error(vm, "tasks.wait: a task can't wait for itself");
    if (task->state == TASK_DONE) {
        *result = NIL_VAL;
        return true;
    }
    if (task->state == TASK_FAILED) {
        task->is_waited_for = true;
        size_t length       = strcspn(task->error, "\n");
        *result             = OBJ_VAL(copy_string(&vm->heap, task->error, (int)length));
        return true;
    }
    enqueue(&task->waiters, t->current);
    return wait_for(vm, WAITS_FOR_TASK, (Obj*)task);
}

/* Adds a value at the end of the channel's ring, which has room for it. */
static void put(VM* vm, ObjChannel* channel, Value value) {
    if (channel->count == channel->size) {
        int    old  = channel->size;
        int    size = GROW_CAPACITY(old);
        if (size > channel->capacity) size = channel->capacity;
        Value* values = ALLOCATE(&vm->heap, Value, size);
        for (int i = 0; i < channel->count; i++) values[i] = channel->values[(channel->first + i) % old];
        FREE_ARRAY(&vm->heap, Value, channel->values, old);
        channel->values = values;
        channel->size   = size;
        channel->first  = 0;
    }
    channel->values[(channel->first + channel->count) % channel->size] = value;
    channel->count++;
}

bool tasks_send(VM* vm, ObjChannel* channel, Value value) {
    Tasks* t = start(vm);
    if (channel->is_closed) return vm_error(vm, "tasks.send: the channel is closed, so nothing can be sent on it");
    if (channel->receivers.first != NULL) {
        deliver_received(t, dequeue(&channel->receivers), value, true);
        return true;
    }
    if (channel->count < channel->capacity) {
        put(vm, channel, value);
        return true;
    }
    t->current->sending = value;
    enqueue(&channel->senders, t->current);
    return wait_for(vm, WAITS_TO_SEND, (Obj*)channel);
}

Value tasks_take_received(VM* vm) {
    ObjTask* task  = tasks_of(vm)->current;
    Value    value = task->received;
    task->received = NIL_VAL;
    return value;
}

bool tasks_receive(VM* vm, ObjChannel* channel, Value* result) {
    Tasks* t = start(vm);
    *result  = BOOL_VAL(true);
    if (channel->count > 0) {
        t->current->received = channel->values[channel->first];
        channel->first = (channel->first + 1) % channel->size;
        channel->count--;
        if (channel->senders.first != NULL) { /* one that waited has room now */
            ObjTask* sender = dequeue(&channel->senders);
            put(vm, channel, sender->sending);
            sender->sending = NIL_VAL;
            deliver(t, sender, NIL_VAL);
        }
        return true;
    }
    if (channel->senders.first != NULL) { /* a channel without room: the value goes straight across */
        ObjTask* sender      = dequeue(&channel->senders);
        t->current->received = sender->sending;
        sender->sending      = NIL_VAL;
        deliver(t, sender, NIL_VAL);
        return true;
    }
    if (channel->is_closed) {
        *result = BOOL_VAL(false);
        return true;
    }
    enqueue(&channel->receivers, t->current);
    return wait_for(vm, WAITS_TO_RECEIVE, (Obj*)channel);
}

bool tasks_close(VM* vm, ObjChannel* channel) {
    Tasks* t = start(vm);
    if (channel->is_closed) return vm_error(vm, "tasks.close: the channel is closed already");
    channel->is_closed = true;
    while (channel->receivers.first != NULL) deliver_received(t, dequeue(&channel->receivers), NIL_VAL, false);
    if (channel->senders.first == NULL) return true;
    Value message = OBJ_VAL(copy_string(&vm->heap, "tasks.send: the channel was closed while this waited to send", 60));
    while (channel->senders.first != NULL) {
        ObjTask* sender = dequeue(&channel->senders);
        sender->sending = NIL_VAL;
        deliver(t, sender, message);
        sender->resume = RESUME_ERROR;
    }
    return true;
}

/* ── For the REPL, system.ask and time.sleep ── */

void tasks_wait_for_line(VM* vm) {
    Tasks* t = tasks_of(vm);
    if (t == NULL) {
        while (!input_has_line()) input_read();
        return;
    }
    set_main_aside(t);
    /* Each task that can run gets a turn first, even if the next line is there already. */
    int turns = 0;
    for (const ObjTask* task = t->ready.first; task != NULL; task = task->next) turns++;
    while (turns-- > 0 && t->ready.first != NULL) run_others(vm, true);
    while (!(t->readers.first == NULL && !t->line_taken && input_has_line())) run_others(vm, true);
    take_main_back(t);
}

bool tasks_ask(VM* vm, LineTaker take, Value* result) {
    Tasks* t = tasks_of(vm);
    if (t->readers.first == NULL && !t->line_taken && input_has_line()) return take(vm, result);
    ObjTask* task = t->current;
    enqueue(&t->readers, task);
    wait_for(vm, WAITS_FOR_INPUT, NULL);
    task->resume = RESUME_LINE;
    task->taking = take;
    return false;
}

bool tasks_sleep(VM* vm, double seconds) {
    Tasks*   t    = tasks_of(vm);
    ObjTask* task = t->current;
    if (seconds <= 0) { /* only lets the others have a turn */
        task->resume       = RESUME_PUSH;
        task->delivered    = NIL_VAL;
        task->has_delivery = true;
        make_ready(t, task);
        vm->switching = true;
        return false;
    }
    task->wakes_at = clock_now() + seconds;
    add_sleeper(&vm->heap, t, task);
    return wait_for(vm, WAITS_TO_SLEEP, NULL);
}

/* ── For sockets and the HTTP client ── */

/* The tasks start, if they haven't, and the main task goes on in the copy of vm_run() for them once it waits. */
static Tasks* start_to_wait(VM* vm) {
    Tasks* t    = start(vm);
    t->entering = false;
    return t;
}

bool tasks_wait_file(VM* vm, int fd, bool to_write, double timeout, bool stops, FileAttempt attempt, Value keep) {
    Tasks*   t    = start_to_wait(vm);
    ObjTask* task = t->current;
    task->fd       = fd;
    task->to_write = to_write;
    task->stops    = stops;
    task->deadline = timeout >= 0 ? clock_now() + timeout : -1;
    task->attempt  = attempt;
    task->sending  = keep;
    task->progress = 0;
    add_task(&vm->heap, &t->files, &t->file_count, &t->file_capacity, task);
    return wait_for(vm, WAITS_FOR_FILE, NULL);
}

static bool waits_for_fd(const ObjTask* task, const void* about) { return task->fd == *(const int*)about; }
static bool can_be_stopped(const ObjTask* task, const void* about) {
    (void)about;
    return task->stops;
}

void tasks_file_closed(VM* vm, int fd) {
    if (tasks_of(vm) != NULL) file_events(vm, FILE_CLOSED, waits_for_fd, &fd);
}

void tasks_stop_files(VM* vm) {
    if (tasks_of(vm) != NULL) file_events(vm, FILE_STOPPED, can_be_stopped, NULL);
}

void tasks_add_source(VM* vm, Source* source) {
    Tasks* t     = start(vm);
    source->next = t->sources;
    t->sources   = source;
}

ObjTask* tasks_current(VM* vm) { return start(vm)->current; }

bool tasks_wait_source(VM* vm, Value keep) {
    Tasks* t            = start_to_wait(vm);
    t->current->sending = keep;
    return wait_for(vm, WAITS_FOR_SOURCE, NULL);
}

void tasks_wake(VM* vm, ObjTask* task, Value value) {
    task->sending = NIL_VAL;
    deliver(tasks_of(vm), task, value);
}
