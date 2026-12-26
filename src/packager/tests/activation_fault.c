// SPDX-License-Identifier: GPL-3.0-only
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int stream_path(FILE *stream, char path[4096]) {
    char fd[64];
    snprintf(fd, sizeof fd, "/proc/self/fd/%d", fileno(stream));
    ssize_t n = readlink(fd, path, 4095);
    if (n < 0) return 0;
    path[n] = '\0';
    return 1;
}

size_t fread(void *data, size_t size, size_t count, FILE *stream) {
    size_t (*next)(void *, size_t, size_t, FILE *) = dlsym(RTLD_NEXT, "fread");
    const char *input = getenv("WIND_FAULT_INPUT");
    char path[4096];
    if (input && stream_path(stream, path) && !strcmp(path, input)) {
        int fd = open("/dev/null", O_WRONLY);
        if (fd >= 0) {
            dup2(fd, fileno(stream));
            close(fd);
        }
    }
    return next(data, size, count, stream);
}

size_t fwrite(const void *data, size_t size, size_t count, FILE *stream) {
    size_t (*next)(const void *, size_t, size_t, FILE *) = dlsym(RTLD_NEXT, "fwrite");
    const char *stage = getenv("WIND_FAULT_STAGED_WRITE");
    char path[4096];
    if (stage && count > 1 && stream_path(stream, path) && !strncmp(path, stage, strlen(stage))) {
        size_t written = next(data, size, count / 2, stream);
        errno = ENOSPC;
        return written;
    }
    return next(data, size, count, stream);
}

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
