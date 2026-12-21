/* SPDX-License-Identifier: MIT */
#define _POSIX_C_SOURCE 200809L
#include "include/windfetch_native.h"
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

/* The default pacman local database has one desc file per package. */
int windfetch_packages(const char *path) {
    DIR *dir = opendir(path);
    if (!dir) return -1;
    int count = 0;
    int fd = dirfd(dir);
    if (fd < 0) { closedir(dir); return -1; }
    for (;;) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            if (errno) count = -1;
            break;
        }
        if (entry->d_name[0] == '.') continue;
        char relative[NAME_MAX + sizeof "/desc"];
        int n = snprintf(relative, sizeof relative, "%s/desc", entry->d_name);
        if (n < 0 || (size_t)n >= sizeof relative) { count = -1; break; }
        struct stat st;
        if (fstatat(fd, relative, &st, 0) != 0) {
            if (errno == ENOENT || errno == ENOTDIR) continue;
            count = -1;
            break;
        }
        if (!S_ISREG(st.st_mode)) continue;
        if (count == INT_MAX) { count = -1; break; }
        ++count;
    }
    if (closedir(dir) != 0) return -1;
    return count;
}

/* Результат копируется до следующего вызова. */
const char *windfetch_disk(const char *path) {
    static char text[128];
    struct statvfs s;
    if (statvfs(path, &s) != 0 || s.f_bfree > s.f_blocks || s.f_bavail > s.f_bfree)
        return "unknown";
    long double used = (long double)(s.f_blocks - s.f_bfree);
    long double available = (long double)s.f_bavail;
    long double denom = used + available;
    if (denom == 0) return "unknown";
    long double ratio = used * 100.0L / denom;
    int percent = (int)ratio;
    if ((long double)percent < ratio) ++percent;
    long double gib_per_block = (long double)(s.f_frsize ? s.f_frsize : s.f_bsize) / 1073741824.0L;
    int n = snprintf(text, sizeof text, "%.1Lf / %.1Lf GiB (%d%% used)",
        used * gib_per_block, (long double)s.f_blocks * gib_per_block, percent);
    return n >= 0 && (size_t)n < sizeof text ? text : "unknown";
}
