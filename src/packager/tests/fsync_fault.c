// SPDX-License-Identifier: GPL-3.0-only
#define _POSIX_C_SOURCE 200809L
#include <dlfcn.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int matches(const char *point, const char *path) {
    return point && (!strcmp(path, point) ||
        (strstr(point, "/.stage-") && !strncmp(path, point, strlen(point))));
}

int fsync(int fd) {
    int (*real_fsync)(int) = dlsym(RTLD_NEXT, "fsync");
    const char *point = getenv("WPK_FAIL_DIRECTORY_SYNC");
    const char *crash = getenv("WPK_KILL_DIRECTORY_SYNC");
    struct stat statbuf;
    if ((point || crash) && !fstat(fd, &statbuf) && S_ISDIR(statbuf.st_mode)) {
        char proc[64], path[4096];
        snprintf(proc, sizeof proc, "/proc/self/fd/%d", fd);
        ssize_t n = readlink(proc, path, sizeof path - 1);
        if (n >= 0) {
            path[n] = '\0';
            if (matches(crash, path)) kill(getpid(), SIGKILL);
            if (matches(point, path)) {
                errno = EIO;
                return -1;
            }
        }
    }
    return real_fsync(fd);
}
