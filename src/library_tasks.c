#include "library_parts.h"
#include "object.h"
#include "tasks.h"
#include <math.h>

/* ── std.tasks, see tasks.h ── */

static bool tasks_spawn_native(VM* vm, const Value* args, Value* result) {
    if (!IS_CLOSURE(args[0]) && !IS_NATIVE(args[0]))
        return vm_error(vm, "tasks.spawn got something else where a function has to be");
    *result = OBJ_VAL(tasks_spawn(vm, args[0]));
    return tasks_go_on(vm, *result);
}

/* Waits for a task to end, and gives what its runtime error says, or nil if it had none. */
static bool tasks_finished_native(VM* vm, const Value* args, Value* result) {
    if (!need_task(vm, "tasks.wait", args[0])) return false;
    return tasks_finished(vm, AS_TASK(args[0]), result);
}

/* The result of a task that has ended without an error. */
static bool tasks_value_native(VM* vm, const Value* args, Value* result) {
    if (!need_task(vm, "tasks.wait", args[0])) return false;
    *result = AS_TASK(args[0])->result;
    return true;
}

static bool tasks_channel_native(VM* vm, const Value* args, Value* result) {
    if (!need_number(vm, "tasks.channel", args[0])) return false;
    double capacity = AS_NUMBER(args[0]);
    if (!need_whole(vm, "tasks.channel", "the capacity", capacity)) return false;
    if (capacity < 0) {
        char text[NUMBER_TEXT_SIZE];
        format_number(capacity, text);
        return vm_error(vm, "tasks.channel: the capacity %s isn't 0 or more", text);
    }
    if (capacity > INT32_MAX) capacity = INT32_MAX; /* more than memory would hold anyway */
    *result = OBJ_VAL(tasks_new_channel(vm, (int)capacity));
    return tasks_go_on(vm, *result);
}

static bool tasks_send_native(VM* vm, const Value* args, Value* result) {
    if (!need_channel(vm, "tasks.send", args[0])) return false;
    *result = NIL_VAL;
    return tasks_send(vm, AS_CHANNEL(args[0]), args[1]);
}

/* Waits while the channel is empty: true when a value came, false when it is closed and empty. */
static bool tasks_take_native(VM* vm, const Value* args, Value* result) {
    if (!need_channel(vm, "tasks.receive", args[0])) return false;
    return tasks_receive(vm, AS_CHANNEL(args[0]), result);
}

/* The value that take() got, which waits on no other task, so no other can take its place. */
static bool tasks_taken_native(VM* vm, const Value* args, Value* result) {
    if (!need_channel(vm, "tasks.receive", args[0])) return false;
    *result = tasks_take_received(vm);
    return true;
}

static bool tasks_close_native(VM* vm, const Value* args, Value* result) {
    if (!need_channel(vm, "tasks.close", args[0])) return false;
    *result = NIL_VAL;
    return tasks_close(vm, AS_CHANNEL(args[0]));
}

const LibraryFunction tasks_functions[] = {
    {"spawn", tasks_spawn_native},     {"finished", tasks_finished_native}, {"value", tasks_value_native},
    {"channel", tasks_channel_native}, {"send", tasks_send_native},         {"take", tasks_take_native},
    {"taken", tasks_taken_native},     {"close", tasks_close_native},       {NULL, NULL},
};
