// SPDX-License-Identifier: GPL-3.0-only

#if defined(__linux__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "build/objectbuild.h"

#ifdef __linux__
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "build/elfaudit.h"
#include "build/platform.h"
#include "codegen/freestanding.h"

static char *append(const char *prefix, size_t n, const char *suffix) {
    size_t m = strlen(suffix);
    if (n > SIZE_MAX - m - 1) return NULL;
    char *result = malloc(n + m + 1);
    if (result) {
        memcpy(result, prefix, n);
        memcpy(result + n, suffix, m + 1);
    }
    return result;
}

static int executable(const char *path) {
    struct stat info;
    return !stat(path, &info) && S_ISREG(info.st_mode) && !access(path, X_OK);
}

static char *find_gcc(const char *name) {
    if (!*name) return NULL;
    if (strchr(name, '/')) return executable(name) ? strdup(name) : NULL;
    const char *path = getenv("PATH");
    if (!path) path = "/usr/bin:/bin";
    for (;;) {
        size_t n = strcspn(path, ":");
        char *prefix = n ? append(path, n, "/") : strdup("./");
        if (!prefix) return NULL;
        char *full = append(prefix, strlen(prefix), name);
        free(prefix);
        if (!full) return NULL;
        if (executable(full)) return full;
        free(full);
        if (!path[n]) return NULL;
        path += n + 1;
    }
}

static int run(char *const args[], FILE *out, FILE *err) {
    int output = out ? fileno(out) : fileno(err), error = fileno(err);
    pid_t pid = fork();
    if (pid < 0) return 0;
    if (pid == 0) {
        if (dup2(output, STDOUT_FILENO) < 0 || dup2(error, STDERR_FILENO) < 0 ||
            setenv("LC_ALL", "C", 1)) _exit(126);
        execv(args[0], args);
        _exit(127);
    }
    int status;
    while (waitpid(pid, &status, 0) < 0) if (errno != EINTR) return 0;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static int compatible_triplet(const char *s) {
    if (strncmp(s, "x86_64-", 7) || strspn(s, "abcdefghijklmnopqrstuvwxyz0123456789_-") != strlen(s))
        return 0;
    static const char *const suffixes[] = {"-elf", "-linux", "-linux-gnu", "-linux-musl"};
    size_t len = strlen(s);
    for (size_t i = 0; i < sizeof suffixes / sizeof *suffixes; i++) {
        size_t n = strlen(suffixes[i]);
        if (len > n && !strcmp(s + len - n, suffixes[i])) return 1;
    }
    return 0;
}

static char *default_path(const char *input) {
    const char *base = strrchr(input, '/');
    base = base ? base + 1 : input;
    const char *dot = strrchr(base, '.');
    return append(base, dot && dot != base ? (size_t)(dot - base) : strlen(base), ".o");
}

static const char *check_destination(const char *output, const WindDiagnostics *diags) {
    struct stat path, input;
    if (!*output) return "the output path is empty";
    if (lstat(output, &path)) return errno == ENOENT ? NULL : "cannot inspect the output path";
    if (!S_ISREG(path.st_mode)) return "the output path is not a regular file";
    for (const WindSource *s = diags->sources; s; s = s->next)
        if (!stat(s->path, &input) && path.st_dev == input.st_dev && path.st_ino == input.st_ino)
            return "output would overwrite a source file";
    return NULL;
}

static WindDiagCode audit_file(const char *object, const Program *program, const WindTargetSpec *profile,
                              char *message, size_t capacity) {
    int fd = open(object, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    struct stat info;
    if (fd < 0 || fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_nlink != 1 ||
        info.st_size < 0 || info.st_size > 64 * 1024 * 1024) {
        if (fd >= 0) close(fd);
        snprintf(message, capacity, "cannot audit an absent, non-regular, or oversized object (%s)", profile->name);
        return WD_TARGET_PROFILE;
    }
    size_t length = (size_t)info.st_size, offset = 0;
    unsigned char *bytes = malloc(length ? length : 1);
    if (bytes) {
        while (offset < length) {
            ssize_t n = read(fd, bytes + offset, length - offset);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            offset += (size_t)n;
        }
    }
    close(fd);
    WindDiagCode result;
    if (!bytes || offset != length) {
        snprintf(message, capacity, "cannot read the temporary object");
        result = WD_IO;
    } else result = wind_audit_elf(bytes, length, program, profile, message, capacity);
    free(bytes);
    return result;
}

int wind_build_object(const Program *program, const WindTargetSpec *profile,
                      const char *compiler, const char *output, const WindSource *source,
                      WindDiagnostics *diags) {
    char *fallback = NULL, *gcc = NULL, *dir = NULL, *cfile = NULL, *object = NULL;
    FILE *probe = NULL, *log = NULL;
    char message[256] = "cannot prepare temporary files for the freestanding build", note[1024] = "";
    WindDiagCode code = WD_IO;
    int made_dir = 0, ok = 0;
    if (!output) output = fallback = default_path(source->path);
    if (!output) goto done;
    const char *problem = check_destination(output, diags);
    if (problem) {
        snprintf(message, sizeof message, "%s", problem);
        goto done;
    }
    gcc = find_gcc(compiler ? compiler : "gcc");
    if (!gcc) {
        code = WD_TARGET_PROFILE;
        snprintf(message, sizeof message, "cannot find GCC executable `%.120s` (%s)",
                 compiler ? compiler : "gcc", profile->name);
        goto done;
    }
    if (!(probe = tmpfile()) || !(log = tmpfile())) goto done;
    char *probe_args[] = {gcc, "-dumpmachine", NULL};
    char triplet[128] = "";
    if (run(probe_args, probe, log)) {
        rewind(probe);
        if (!fgets(triplet, sizeof triplet, probe) || !strchr(triplet, '\n') || fgetc(probe) != EOF)
            triplet[0] = '\0';
        triplet[strcspn(triplet, "\n")] = '\0';
    }
    if (!compatible_triplet(triplet)) {
        code = WD_TARGET_PROFILE;
        snprintf(message, sizeof message, "incompatible GCC target for %s; `-dumpmachine` must report x86_64 ELF",
                 profile->name);
        goto done;
    }
    char *identify[] = {gcc, "-dM", "-E", "-ffreestanding", "-x", "c", "/dev/null", NULL};
    long start = ftell(probe);
    if (start < 0 || !run(identify, probe, log) || fseek(probe, start, SEEK_SET)) {
        code = WD_TARGET_PROFILE;
        snprintf(message, sizeof message, "cannot identify the C compiler for %s", profile->name);
        goto done;
    }
    int clang = 0;
    char macro[512];
    while (fgets(macro, sizeof macro, probe))
        if (!strcmp(macro, "#define __clang__ 1\n")) clang = 1;
    const char *slash = strrchr(output, '/');
    dir = slash ? append(output, (size_t)(slash - output) + 1, ".wind-XXXXXX") : strdup("./.wind-XXXXXX");
    if (dir && dir[0] != '/' && dir[0] != '.') {
        char *prefixed = append("./", 2, dir);
        free(dir);
        dir = prefixed;
    }
    if (!dir || !mkdtemp(dir)) goto done;
    made_dir = 1;
    cfile = append(dir, strlen(dir), "/unit.c");
    object = append(dir, strlen(dir), "/unit.o");
    if (!cfile || !object) goto done;
    FILE *out = fopen(cfile, "wb");
    if (!out) goto done;
    int wrote = wind_emit_freestanding_c(out, program, profile);
    if (fclose(out) || !wrote) goto done;

    char runtime_dir[WIND_PATH_CAP];
    if (program->freestanding_memcheck && !wind_runtime_path(runtime_dir)) {
        snprintf(message, sizeof message, "cannot locate the Freestanding Memcheck runtime headers");
        goto done;
    }
    char *args[] = {gcc, "-c", "-std=gnu11", "-O2", "-ffreestanding", "-fno-stack-protector",
        "-fno-lto", "-fno-pic", "-fno-pie", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
        "-fno-ident", "-fno-function-sections", "-fno-data-sections",
        clang ? "-fno-merge-all-constants" : "-fno-merge-constants",
        clang ? "-fbasic-block-sections=none" : "-fno-reorder-functions",
        clang ? "-fno-split-machine-functions" : "-fno-reorder-blocks-and-partition",
        "-m64", "-march=x86-64", "-mtune=generic", "-mno-red-zone", "-mcmodel=small",
        "-mgeneral-regs-only", "-fcf-protection=none", "-Wa,--noexecstack",
        "-x", "c", "-o", object, cfile, NULL, NULL, NULL, NULL};
    /* GNU as сохраняет раздельные таблицы строк для строгого аудита ELF. */
    size_t i = 0;
    while (args[i]) ++i;
    if (clang) args[i++] = "-fno-integrated-as";
    if (program->freestanding_memcheck) {
        args[i++] = "-iquote";
        args[i] = runtime_dir;
    }
    if (fseek(log, 0, SEEK_END)) goto done;
    long log_start = ftell(log);
    if (log_start < 0) goto done;
    if (!run(args, NULL, log)) {
        code = WD_GCC;
        snprintf(message, sizeof message, "%s could not compile the freestanding C for %s", clang ? "Clang" : "GCC", profile->name);
        if (!fseek(log, log_start, SEEK_SET)) {
            size_t n = fread(note, 1, sizeof note - 1, log);
            note[n] = '\0';
            while (n && (note[n - 1] == '\n' || note[n - 1] == '\r')) note[--n] = '\0';
        }
        goto done;
    }
    code = audit_file(object, program, profile, message, sizeof message);
    if (code) goto done;
    problem = check_destination(output, diags);
    if (problem || rename(object, output)) {
        code = WD_IO;
        snprintf(message, sizeof message, "%s", problem ? problem : "cannot publish the audited object");
        goto done;
    }
    ok = 1;
    if (diags->mode != DIAG_COMPACT && diags->mode != DIAG_SIMPLE)
        fprintf(stderr, "Done: %s\n", output);
done:
    if (!ok) wind_diag_emit(diags, &(WindDiagnostic){.code = code, .source = source, .message = message,
                                                    .note = *note ? note : NULL});
    if (probe) fclose(probe);
    if (log) fclose(log);
    if (cfile) unlink(cfile);
    if (object) unlink(object);
    if (made_dir) rmdir(dir);
    free(object);
    free(cfile);
    free(dir);
    free(gcc);
    free(fallback);
    return ok;
}
#else
int wind_build_object(const Program *program, const WindTargetSpec *profile,
                      const char *compiler, const char *output, const WindSource *source,
                      WindDiagnostics *diags) {
    (void)program; (void)profile; (void)compiler; (void)output;
    wind_diag_emit(diags, &(WindDiagnostic){.code = WD_TARGET_PROFILE, .source = source,
                                           .message = "freestanding object builds require a Linux host"});
    return 0;
}
#endif
