// SPDX-License-Identifier: GPL-3.0-only
#ifndef WIND_STDLIB_TYPES_H
#define WIND_STDLIB_TYPES_H

typedef struct {
    const char *module, *name, *entry;
    WType result;
    int nargs;
    WType args[3];
} StdlibFunction;

static inline const StdlibFunction *stdlib_function(const char *module, const char *name) {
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
        {"thread", "yield", "_wstd_yield", WT_VOID, 0, {0}},
    };
    for (size_t i = 0; i < sizeof functions / sizeof *functions; i++)
        if (!strcmp(module, functions[i].module) && !strcmp(name, functions[i].name)) return functions + i;
    return NULL;
}

#endif
