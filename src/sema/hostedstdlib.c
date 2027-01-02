// SPDX-License-Identifier: GPL-3.0-only

#include "sema/hostedstdlib.h"
#include <string.h>

const StdlibFunction *hosted_shared_method(TypeId type, const char *name) {
    static const StdlibFunction operations[] = {
        {"Atomic", "load", "wind_atomic_load", WT_INT, 0, {0}},
        {"Atomic", "store", "wind_atomic_store", WT_VOID, 1, {WT_INT}},
        {"Atomic", "exchange", "wind_atomic_exchange", WT_INT, 1, {WT_INT}},
        {"Atomic", "compare_exchange", "wind_atomic_compare_exchange", WT_BOOL, 2, {WT_INT, WT_INT}},
        {"Mutex", "recover", "wind_mutex_recover", WT_BOOL, 1, {WT_INT}},
        {"Condvar", "wait", "wind_cond_wait", WT_VOID, 0, {0}},
        {"Condvar", "notify_all", "wind_cond_notify_all", WT_VOID, 0, {0}},
        {"Condvar", "notify_one", "wind_cond_notify_one", WT_VOID, 0, {0}},
        {"Channel", "try_recv", "wind_value_try_recv", WT_BOOL, 1, {WT_INT}},
        {"Channel", "send", "wind_channel_send", WT_VOID, 1, {WT_INT}},
        {"Channel", "try_send", "wind_channel_try_send", WT_BOOL, 1, {WT_INT}},
        {"Channel", "recv", "wind_channel_recv", WT_INT, 0, {0}},
        {"Channel", "close", "wind_channel_close", WT_VOID, 0, {0}}
    };
    if (!wind_shared_type(type)) return NULL;
    const char *module = type == WT_ATOMIC_INT ? "Atomic" : type == WT_MUTEX_INT ? "Mutex" :
                         type == WT_CONDVAR ? "Condvar" : "Channel";
    for (size_t i = 0; i < sizeof operations / sizeof *operations; i++)
        if (!strcmp(operations[i].module, module) && !strcmp(operations[i].name, name)) return &operations[i];
    return NULL;
}

const StdlibFunction *hosted_stdlib_function(const char *module, const char *name) {
    static const StdlibFunction functions[] = {
        {"random", "int_below", "_wstd_random_int", WT_INT, 1, {WT_INT}},
        {"strings", "size", "_wstd_size", WT_INT, 1, {WT_STR}},
        {"strings", "contains", "_wstd_contains", WT_BOOL, 2, {WT_STR, WT_STR}},
        {"strings", "slice", "_wstd_slice", WT_STR, 3, {WT_STR, WT_INT, WT_INT}},
        {"bytes", "size", "_wstd_size", WT_INT, 1, {WT_STR}},
        {"bytes", "at", "_wstd_byte", WT_INT, 2, {WT_STR, WT_INT}},
        {"bytes", "hex", "_wstd_hex", WT_STR, 1, {WT_STR}},
        {"path", "join", "_wstd_join", WT_STR, 2, {WT_STR, WT_STR}},
        {"path", "basename", "_wstd_basename", WT_STR, 1, {WT_STR}},
        {"fs", "exists", "_wstd_exists", WT_BOOL, 1, {WT_STR}},
        {"fs", "is_dir", "_wstd_is_dir", WT_BOOL, 1, {WT_STR}},
        {"fs", "mkdir", "_wstd_mkdir", WT_BOOL, 1, {WT_STR}},
        {"fs", "remove_file", "_wstd_remove_file", WT_BOOL, 1, {WT_STR}},
        {"io", "read_text", "_wf_read", WT_STR, 1, {WT_STR}},
        {"io", "write_text", "_wf_write", WT_VOID, 2, {WT_STR, WT_STR}},
        {"io", "append_text", "_wf_append", WT_VOID, 2, {WT_STR, WT_STR}},
        {"os", "cwd", "_wstd_cwd", WT_STR, 0, {0}},
        {"os", "platform", "_wstd_platform", WT_STR, 0, {0}},
        {"terminal", "is_tty", "_wstd_is_tty", WT_BOOL, 0, {0}},
        {"thread", "cpu_count", "_wstd_cpus", WT_INT, 0, {0}},
        {"thread", "atomic", "wind_atomic_new", WT_ATOMIC_INT, 1, {WT_INT}},
        {"thread", "mutex", "wind_mutex_new", WT_MUTEX_INT, 1, {WT_INT}},
        {"thread", "condvar", "wind_cond_new", WT_CONDVAR, 0, {0}},
        {"thread", "channel", "wind_channel_new", WT_CHANNEL_INT, 1, {WT_INT}},
        {"thread", "yield", "_wstd_yield", WT_VOID, 0, {0}},
        {"thread", "current_id", "wind_thread_id", WT_INT, 0, {0}},
        {"thread", "stop_requested", "wind_thread_stop_requested", WT_BOOL, 0, {0}},
    };
    for (size_t i = 0; i < sizeof functions / sizeof *functions; i++)
        if (!strcmp(module, functions[i].module) && !strcmp(name, functions[i].name)) return functions + i;
    return NULL;
}

HostedBuiltinModule hosted_builtin_module(const char *name) {
    if (!strcmp(name, "time")) return HOSTED_TIME;
    if (!strcmp(name, "file")) return HOSTED_FILE;
    if (!strcmp(name, "http")) return HOSTED_HTTP;
    if (!strcmp(name, "json")) return HOSTED_JSON;
    return HOSTED_NO_MODULE;
}

const HostedBuiltin *hosted_builtin_method(HostedBuiltinModule module, const char *name) {
    static const HostedBuiltin methods[] = {
        {HOSTED_TIME, "now", "_wtime_now", WT_INT, 0},
        {HOSTED_TIME, "clock", "_wtime_clock", WT_FRAC, 0},
        {HOSTED_TIME, "sleep", "_wtime_sleep", WT_VOID, 1},
        {HOSTED_FILE, "write", "_wf_write", WT_VOID, 2},
        {HOSTED_FILE, "append", "_wf_append", WT_VOID, 2},
        {HOSTED_FILE, "read", "_wf_read", WT_STR, 1},
        {HOSTED_FILE, "exists", "_wf_exists", WT_BOOL, 1},
        {HOSTED_HTTP, "get", "_wh_get", WT_STR, 1},
        {HOSTED_HTTP, "post", "_wh_post", WT_STR, 2},
        {HOSTED_JSON, "parse", "_wj_parse", WT_JSON, 1},
        {HOSTED_JSON, "decode", "_wj_parse", WT_JSON, 1},
        {HOSTED_JSON, "encode", "_wj_encode", WT_STR, 1},
        {HOSTED_JSON_VALUE, "str", "_wj_str", WT_STR, 0},
        {HOSTED_JSON_VALUE, "int", "_wj_int", WT_INT, 0},
        {HOSTED_JSON_VALUE, "frac", "_wj_frac", WT_FRAC, 0},
        {HOSTED_JSON_VALUE, "bool", "_wj_bool", WT_BOOL, 0},
        {HOSTED_JSON_VALUE, "len", "_wj_len", WT_INT, 0},
        {HOSTED_JSON_VALUE, "type", "_wj_type", WT_STR, 0},
        {HOSTED_JSON_VALUE, "get", "_wj_get", WT_JSON, 1},
        {HOSTED_JSON_VALUE, "at", "_wj_at", WT_JSON, 1},
        {HOSTED_JSON_VALUE, "has", "_wj_has", WT_BOOL, 1}
    };
    for (size_t i = 0; i < sizeof methods / sizeof *methods; ++i)
        if (methods[i].module == module && !strcmp(methods[i].name, name)) return &methods[i];
    return NULL;
}
