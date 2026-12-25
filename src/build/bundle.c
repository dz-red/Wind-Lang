// SPDX-License-Identifier: GPL-3.0-only
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "build/bundle.h"
#include "build/platform.h"
#include "wndpkg/ffi.h"
#include <stdlib.h>
#include <string.h>

#if defined(__linux__) || defined(__APPLE__)
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif
#include <unistd.h>

static const char *base(const char *path) { return strrchr(path, '/') + 1; }

static int copy_checked(const char *path, const char *dest, const char *hash) {
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    struct stat st;
    FILE *in;
    if (fd < 0) return 0;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || !(in = fdopen(fd, "rb"))) {
        close(fd);
        return 0;
    }
    FILE *out = fopen(dest, "w+bx");
    int ok = out != NULL;
    char buf[32768];
    size_t n, total = 0;
    while (ok && (n = fread(buf, 1, sizeof buf, in))) {
        total += n;
        ok = total <= 256u*1024*1024 && fwrite(buf, 1, n, out) == n;
    }
    ok = ok && !ferror(in) && !fseek(out, 0, SEEK_SET) && wpk_check_digest(out, hash);
    fclose(in);
    if (out && fclose(out)) ok = 0;
    return ok;
}

char *wind_stage_library(WindBundle *b, const char *output, const char *path, const char *hash) {
    if (!strrchr(path, '/')) return NULL;
    for (int i = 0; i < b->count; i++)
        if (!strcmp(path, b->sources[i]))
            return !strcmp(hash, b->hashes[i]) ? b->files[i] : NULL;
    if (b->count == WIND_FILES) return NULL;
    if (!b->count) {
        if (snprintf(b->temp, WPK_PATH, "%s.tmp.XXXXXX", output) >= WPK_PATH || !mkdtemp(b->temp)) {
            b->temp[0] = 0;
            return NULL;
        }
        if (snprintf(b->libs, WPK_PATH, "%s/lib", b->temp) >= WPK_PATH || mkdir(b->libs, 0700)) {
            b->libs[0] = 0;
            return NULL;
        }
    }
    char name[WPK_NAME];
    if (wpk_shared(path)) {
        for (int i = 0; i < b->count; i++)
            if (!strcmp(base(path), base(b->files[i]))) return NULL;
        if (strlen(base(path)) >= sizeof name) return NULL;
        strcpy(name, base(path));
        b->shared++;
    } else snprintf(name, sizeof name, "%d.a", b->count);
    char *dest = NULL;
    if (asprintf(&dest, "%s/%s", b->libs, name) < 0) return NULL;
    b->hashes[b->count] = hash;
    b->sources[b->count] = path;
    b->files[b->count++] = dest;
    if (!copy_checked(path, dest, hash)) return NULL;
#ifdef __APPLE__
    if (wpk_shared(path)) {
        char *verify[] = {"/usr/bin/codesign", "--verify", "--strict", dest, NULL};
        if (wind_spawn(verify, NULL, 1)) return NULL;
    }
#endif
    return dest;
}

static int matches(WindBundle *b) {
    int fd = open(b->dest, O_DIRECTORY | O_NOFOLLOW | O_RDONLY);
    if (fd < 0) return 0;
    DIR *dir = fdopendir(fd);
    if (!dir) { close(fd); return 0; }
    int count = 0;
    struct dirent *e;
    while ((e = readdir(dir))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        int i = 0;
        while (i < b->count && strcmp(base(b->files[i]), e->d_name)) i++;
        if (i == b->count || !wpk_shared(e->d_name)) goto fail;
        int f = openat(fd, e->d_name, O_RDONLY | O_NONBLOCK | O_NOFOLLOW);
        if (f < 0) goto fail;
        struct stat st;
        FILE *in;
        if (fstat(f, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1 || !(in = fdopen(f, "rb"))) {
            close(f);
            goto fail;
        }
        int ok = wpk_check_digest(in, b->hashes[i]);
        fclose(in);
        if (!ok) goto fail;
        count++;
    }
    closedir(dir);
    return count == b->shared;
fail:
    closedir(dir);
    return 0;
}

int wind_bundle_link(WindBundle *b, const char *output, char **args, int index, FILE *log) {
    if (!b->shared) return !wind_spawn(args, log, 1);
    char list[WIND_FILES * WPK_SHA256 + 1] = "", hash[WPK_SHA256];
    for (int i = 0; i < b->count; i++)
        if (wpk_shared(b->files[i])) strcat(list, b->hashes[i]);
    if (!wpk_digest(NULL, list, hash) ||
        snprintf(b->dest, WPK_PATH, "%s.libs-%s", output, hash) >= WPK_PATH) return 0;
#ifdef __APPLE__
    snprintf(b->option, sizeof b->option, "-Wl,-rpath,@executable_path/app.libs-%s", hash);
#else
    snprintf(b->option, sizeof b->option, "-Wl,--enable-new-dtags,-rpath,$ORIGIN/app.libs-%s", hash);
#endif
    char exe[WPK_PATH];
    if (snprintf(exe, sizeof exe, "%s/app", b->temp) >= WPK_PATH) return 0;
    args[index] = exe;
    size_t n = 0;
    while (args[n]) n++;
    args[n++] = b->option;
    args[n] = NULL;
    if (wind_spawn(args, log, 1)) return 0;
    for (int i = 0; i < b->count; i++)
        if (!wpk_shared(b->files[i]) && unlink(b->files[i])) return 0;
    /* Сначала библиотеки; до последнего rename прежний app остаётся рабочим. */
#ifdef __APPLE__
    char *sign[] = {"/usr/bin/codesign", "--force", "--sign", "-", "--timestamp=none", exe, NULL};
    if (wind_spawn(sign, log, 1)) return 0;
    if (!renamex_np(b->libs, b->dest, RENAME_EXCL))
#else
    enum { no_replace = 1 };
    if (!syscall(SYS_renameat2, AT_FDCWD, b->libs, AT_FDCWD, b->dest, no_replace))
#endif
        b->temporary_result = strcmp(output, "./app") != 0;
    else if (!matches(b)) return 0;
    return !rename(exe, output);
}

static void remove_libraries(const WindBundle *b, const char *path) {
    if (*path) {
        int fd = open(path, O_DIRECTORY | O_NOFOLLOW | O_RDONLY);
        if (fd >= 0) {
            for (int i = 0; i < b->count; i++) unlinkat(fd, base(b->files[i]), 0);
            close(fd);
            rmdir(path);
        }
    }
}

void wind_bundle_clean(WindBundle *b) {
    remove_libraries(b, b->libs);
    if (b->temporary_result) remove_libraries(b, b->dest);
    if (*b->temp) {
        int fd = open(b->temp, O_DIRECTORY | O_NOFOLLOW | O_RDONLY);
        if (fd >= 0) {
            unlinkat(fd, "app", 0);
            close(fd);
            rmdir(b->temp);
        }
    }
    for (int i = 0; i < b->count; i++) free(b->files[i]);
}
#elif defined(_WIN32)
#include <windows.h>
#include "wind_path.h"

static void remove_file(const char *file) {
    wchar_t *wide = wind_path_wide(file);
    if (wide) DeleteFileW(wide);
    free(wide);
}

char *wind_stage_library(WindBundle *b, const char *output, const char *path, const char *hash) {
    (void)output;
    const char *base = strrchr(path, '/');
    if (!base) return NULL;
    for (int i = 0; i < b->count; i++) {
        if (!strcmp(path, b->sources[i])) return !strcmp(hash, b->hashes[i]) ? b->files[i] : NULL;
        if (wpk_shared(path) && !_stricmp(base, strrchr(b->files[i], '/'))) return NULL;
    }
    if (b->count == WIND_FILES || (!b->count && !wind_scratch_dir(b->temp))) return NULL;
    char *dest = malloc(WPK_PATH);
    if (!dest) return NULL;
    int n = wpk_shared(path) ? snprintf(dest, WPK_PATH, "%s%s", b->temp, base) :
        snprintf(dest, WPK_PATH, "%s/%d.a", b->temp, b->count);
    if (n < 0 || n >= WPK_PATH) { free(dest); return NULL; }
    wchar_t *from = wind_path_wide(path), *to = wind_path_wide(dest);
    int copied = from && to && CopyFileW(from, to, TRUE);
    free(from);
    free(to);
    if (!copied) { free(dest); return NULL; }
    b->sources[b->count] = path;
    b->hashes[b->count] = hash;
    b->files[b->count++] = dest;
    if (wpk_shared(path)) b->shared++;
    FILE *f = wind_fopen(dest, "rb");
    int ok = f && wpk_check_digest(f, hash);
    if (f) fclose(f);
    return ok ? dest : NULL;
}

int wind_bundle_link(WindBundle *b, const char *output, char **args, int index, FILE *log) {
    if (!b->shared) return !wind_spawn(args, log, 1);
    char exe[WPK_PATH];
    if (snprintf(exe, sizeof exe, "%s/app.exe", b->temp) >= WPK_PATH) return 0;
    args[index] = exe;
    if (wind_spawn(args, log, 1)) return 0;
    const char *slash = strrchr(output, '/');
    if (!slash) return 0;
    b->temporary_result = strcmp(output, "./app.exe") != 0;
    for (int i = 0; i < b->count; ++i) {
        if (!wpk_shared(b->files[i])) continue;
        char dll[WPK_PATH];
        if (snprintf(dll, sizeof dll, "%.*s%s", (int)(slash - output), output,
                     strrchr(b->files[i], '/')) >= WPK_PATH) return 0;
        wchar_t *from = wind_path_wide(b->files[i]), *to = wind_path_wide(dll);
        int copied = from && to && CopyFileW(from, to, TRUE);
        free(from);
        free(to);
        if (!copied) return 0;
        remove_file(b->files[i]);
        strcpy(b->files[i], dll);
    }
    wchar_t *from = wind_path_wide(exe), *to = wind_path_wide(output);
    int ok = from && to && MoveFileExW(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH);
    free(from);
    free(to);
    if (ok && !b->temporary_result)
        for (int i = 0; i < b->count; ++i) if (wpk_shared(b->files[i])) b->files[i][0] = 0;
    return ok;
}

void wind_bundle_clean(WindBundle *b) {
    for (int i = 0; i < b->count; i++) {
        if (*b->files[i]) remove_file(b->files[i]);
        free(b->files[i]);
    }
    if (*b->temp) {
        char exe[WPK_PATH];
        if (snprintf(exe, sizeof exe, "%s/app.exe", b->temp) < WPK_PATH) remove_file(exe);
        wchar_t *dir = wind_path_wide(b->temp);
        if (dir) RemoveDirectoryW(dir);
        free(dir);
    }
}
#else
char *wind_stage_library(WindBundle *b, const char *output, const char *path, const char *hash) {
    (void)b; (void)output; (void)path; (void)hash;
    return NULL;
}
int wind_bundle_link(WindBundle *b, const char *output, char **args, int index, FILE *log) {
    (void)b; (void)output; (void)index;
    return !wind_spawn(args, log, 1);
}
void wind_bundle_clean(WindBundle *b) { (void)b; }
#endif
