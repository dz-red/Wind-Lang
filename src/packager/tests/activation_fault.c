// SPDX-License-Identifier: GPL-3.0-only
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int rename(const char *from, const char *to) {
    const char *lock = getenv("WIND_FAULT_LOCK"), *action = getenv("WIND_FAULT_ACTION");
    if (lock && action && !strcmp(to, lock)) {
        if (!strcmp(action, "crash")) _exit(73);
        errno = ENOSPC;
        return -1;
    }
    int (*next)(const char *, const char *) = dlsym(RTLD_NEXT, "rename");
    return next(from, to);
}
