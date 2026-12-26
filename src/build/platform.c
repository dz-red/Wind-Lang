// SPDX-License-Identifier: GPL-3.0-only
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _XOPEN_SOURCE 700
#endif
#include "build/platform.h"
#include "wind_path.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <wchar.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/auxv.h>
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#endif

int wind_executable_path(char out[WIND_PATH_CAP]) {
#ifdef _WIN32
    wchar_t path[WIND_PATH_CAP];
    DWORD n = GetModuleFileNameW(NULL, path, WIND_PATH_CAP);
    if (!n || n >= WIND_PATH_CAP) return 0;
    return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, -1,
                               out, WIND_PATH_CAP, NULL, NULL) > 0;
#elif defined(__APPLE__)
    char path[WIND_PATH_CAP];
    uint32_t size = sizeof path;
    if (_NSGetExecutablePath(path, &size) != 0) return 0;
    char *resolved = realpath(path, NULL);
    if (!resolved) return 0;
    int n = snprintf(out, WIND_PATH_CAP, "%s", resolved);
    free(resolved);
    return n >= 0 && n < WIND_PATH_CAP;
#elif defined(__linux__)
    ssize_t n = readlink("/proc/self/exe", out, WIND_PATH_CAP);
    if (n >= 0 && n < WIND_PATH_CAP) { out[n] = '\0'; return 1; }
    const char *invoked = (const char *)getauxval(AT_EXECFN);
    char *resolved = invoked ? realpath(invoked, NULL) : NULL;
    if (!resolved) return 0;
    int size = snprintf(out, WIND_PATH_CAP, "%s", resolved);
    free(resolved);
    return size >= 0 && size < WIND_PATH_CAP;
#else
    (void)out;
    return 0;
#endif
}

int wind_runtime_path(char out[WIND_PATH_CAP]) {
    char exe[WIND_PATH_CAP];
    if (!wind_executable_path(exe)) {
        fputs("[wind] cannot locate the Wind executable\n", stderr);
        return 0;
    }
#ifdef _WIN32
    for (char *p = exe; *p; p++) if (*p == '\\') *p = '/';
#endif
    char *base = strrchr(exe, '/');
    if (!base) return 0;
    *base = '\0';
    const char *layouts[] = {"../share/wind/runtime", "runtime"};
    for (size_t i = 0; i < sizeof layouts / sizeof *layouts; i++) {
        int n = snprintf(out, WIND_PATH_CAP, "%s/%s", exe, layouts[i]);
        if (n < 0 || n >= WIND_PATH_CAP) continue;
        char probe[WIND_PATH_CAP];
        n = snprintf(probe, sizeof probe, "%s/hosted.c", out);
        if (n < 0 || (size_t)n >= sizeof probe) continue;
        FILE *f = wind_fopen(probe, "rb");
        if (f) { fclose(f); return 1; }
    }
    fputs("[wind] cannot locate the runtime next to wind or in ../share/wind/runtime\n", stderr);
    return 0;
}

#ifdef _WIN32
FILE *wind_temp_stream(void) {
    wchar_t dir[MAX_PATH], file[MAX_PATH];
    DWORD len = GetTempPathW(MAX_PATH, dir);
    if (!len || len >= MAX_PATH || !GetTempFileNameW(dir, L"wnd", 0, file)) return NULL;
    FILE *stream = _wfopen(file, L"w+bDN");
    if (!stream) DeleteFileW(file);
    return stream;
}

int wind_scratch_dir(char out[WIND_PATH_CAP]) {
    wchar_t temp[WIND_PATH_CAP];
    DWORD len = GetTempPathW(WIND_PATH_CAP, temp);
    if (!len || len >= WIND_PATH_CAP) return 0;
    char *parent = wind_path_utf8(temp);
    if (!parent) return 0;
    int ok = 0;
    unsigned long pid = GetCurrentProcessId(), tick = GetTickCount();
    for (unsigned i = 0; i < 100; i++) {
        int n = snprintf(out, WIND_PATH_CAP, "%sWind-%lu-%lu-%u", parent, pid, tick, i);
        if (n < 0 || n >= WIND_PATH_CAP) break;
        wchar_t *path = wind_path_wide(out);
        if (!path) break;
        ok = CreateDirectoryW(path, NULL);
        DWORD error = GetLastError();
        free(path);
        if (ok || error != ERROR_ALREADY_EXISTS) break;
    }
    free(parent);
    return ok;
}

void wind_scratch_clean(const char *dir, const char *source, const char *app) {
    wchar_t *d = wind_path_wide(dir);
    wchar_t *s = source ? wind_path_wide(source) : NULL;
    wchar_t *a = app ? wind_path_wide(app) : NULL;
    if (s) DeleteFileW(s);
    if (a) DeleteFileW(a);
    if (d) RemoveDirectoryW(d);
    free(d); free(s); free(a);
}

static int command_line(wchar_t line[32767], char *const args[]) {
    size_t n = 0;
#define PUT(c) do { if (n >= 32766) { free(w); return 0; } line[n++] = (c); } while (0)
    for (int i = 0; args[i]; i++) {
        wchar_t *w = wind_path_wide(args[i]);
        if (!w) return 0;
        if (i) PUT(L' ');
        PUT(L'"');
        size_t slashes = 0;
        for (const wchar_t *p = w; ; p++) {
            if (*p == L'\\') { slashes++; continue; }
            if (!*p || *p == L'"') slashes *= 2;
            while (slashes) { PUT(L'\\'); slashes--; }
            if (!*p) break;
            if (*p == L'"') PUT(L'\\');
            PUT(*p);
        }
        PUT(L'"');
        free(w);
    }
#undef PUT
    line[n] = 0;
    return 1;
}

static int process_image(const char *arg, wchar_t image[WIND_PATH_CAP]) {
    wchar_t *name = wind_path_wide(arg);
    if (!name) return 0;
    for (wchar_t *p = name; *p; ++p) if (*p == L'/') *p = L'\\';
    DWORD len = 0;
    wchar_t *last = wcsrchr(name, L'\\');
    if (last || wcschr(name, L':')) {
        len = GetFullPathNameW(name, WIND_PATH_CAP, image, NULL);
        if (len && len < WIND_PATH_CAP && !wcschr(last ? last + 1 : name, L'.')) {
            if (len + 4 >= WIND_PATH_CAP) len = 0;
            else wcscpy(image + len, L".exe");
        }
    } else {
        DWORD cap = GetEnvironmentVariableW(L"PATH", NULL, 0);
        wchar_t *path = cap ? malloc((size_t)cap * sizeof *path) : NULL;
        if (path) {
            DWORD size = GetEnvironmentVariableW(L"PATH", path, cap);
            if (size && size < cap) len = SearchPathW(path, name, L".exe", WIND_PATH_CAP, image, NULL);
            free(path);
        }
    }
    free(name);
    return len && len < WIND_PATH_CAP;
}

#ifdef _WIN64
int wind_ucrt_compiler(const char *compiler) {
    static const wchar_t *const overrides[] = {
        L"WIND_RUNTIME_SOURCE", L"GCC_EXEC_PREFIX", L"COMPILER_PATH", L"LIBRARY_PATH",
        L"CPATH", L"C_INCLUDE_PATH", L"INCLUDE", L"CCC_OVERRIDE_OPTIONS", L"CLANG_NO_DEFAULT_CONFIG"
    };
    for (size_t i = 0; i < sizeof overrides / sizeof *overrides; i++) {
        SetLastError(ERROR_SUCCESS);
        if (GetEnvironmentVariableW(overrides[i], NULL, 0) || GetLastError() != ERROR_ENVVAR_NOT_FOUND)
            return 0;
    }
    wchar_t image[WIND_PATH_CAP];
    if (!process_image(compiler, image)) return 0;
    for (wchar_t *p = image; *p; p++) if (*p == L'/') *p = L'\\';
    const wchar_t *gcc_suffix = L"\\ucrt64\\bin\\gcc.exe";
    const wchar_t *clang_suffix = L"\\ucrt64\\bin\\clang.exe";
    size_t n = wcslen(image);
    int gcc = n > wcslen(gcc_suffix) && !_wcsicmp(image + n - wcslen(gcc_suffix), gcc_suffix);
    int clang = n > wcslen(clang_suffix) && !_wcsicmp(image + n - wcslen(clang_suffix), clang_suffix);
    if (!gcc && !clang) return 0;

    /* Пользовательские specs и Clang config могут менять ABI и инструментирование. */
    FILE *log = wind_temp_stream();
    if (!log) return 0;
    char *args[] = {(char *)compiler, "-v", NULL};
    int ok = wind_spawn(args, log, 1) == 0 && fseek(log, 0, SEEK_SET) == 0;
    char line[8192];
    int stock = 0, target = 0, ucrt = clang;
    while (ok && fgets(line, sizeof line, log)) {
        line[strcspn(line, "\r\n")] = 0;
        if (gcc) {
            if (!strncmp(line, "Reading specs from ", 19)) ok = 0;
            if (!strcmp(line, "Target: x86_64-w64-mingw32")) target = 1;
            if (!strncmp(line, "Configured with: ", 17) && strstr(line, "--prefix=/ucrt64 ")) ucrt = 1;
            if (!strncmp(line, "gcc version ", 12) && strstr(line, "Built by MSYS2 project")) stock = 1;
        } else {
            if (!strncmp(line, "Configuration file:", 19)) ok = 0;
            if (!strcmp(line, "Target: x86_64-w64-windows-gnu")) target = 1;
            if (!strncmp(line, "clang version ", 14) && strstr(line, "msys2/MINGW-packages")) stock = 1;
        }
    }
    ok = ok && !ferror(log) && stock && target && ucrt;
    fclose(log);
    return ok;
}
#endif

static HANDLE redirect_file(FILE *file) {
    HANDLE self = GetCurrentProcess(), handle = NULL;
    if (!DuplicateHandle(self, (HANDLE)_get_osfhandle(_fileno(file)), self,
                         &handle, 0, TRUE, DUPLICATE_SAME_ACCESS)) return NULL;
    return handle;
}

static wchar_t *environment_block(char *const env[]) {
    wchar_t *block = calloc(32767, sizeof *block);
    if (!block) return NULL;
    size_t used = 0;
    for (size_t i = 0; env[i]; ++i) {
        wchar_t *item = wind_path_wide(env[i]);
        size_t n = item ? wcslen(item) + 1 : 0;
        if (!n || n >= 32767 - used) { free(item); free(block); return NULL; }
        memcpy(block + used, item, n * sizeof *item);
        used += n;
        free(item);
    }
    return block;
}

static int spawn(char *const args[], FILE *log, int c_locale, FILE *output,
                 const char *directory, char *const env[]) {
    wchar_t line[32767];
    if (!command_line(line, args)) {
        fputs("[wind] invalid or oversized process arguments\n", stderr);
        return 127;
    }
    wchar_t image[WIND_PATH_CAP];
    if (!process_image(args[0], image)) {
        fprintf(log ? log : stderr, "[wind] cannot find executable: %s\n", args[0]);
        if (log) fflush(log);
        return 127;
    }
    STARTUPINFOW si = {.cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES};
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    HANDLE redirected = log ? redirect_file(log) : NULL, printed = output ? redirect_file(output) : NULL;
    wchar_t *cwd = directory ? wind_path_wide(directory) : NULL;
    wchar_t *block = env ? environment_block(env) : NULL;
    if ((log && !redirected) || (output && !printed) || (directory && !cwd) || (env && !block)) {
        if (redirected) CloseHandle(redirected);
        if (printed) CloseHandle(printed);
        free(cwd);
        free(block);
        return 127;
    }
    if (redirected) si.hStdError = redirected;
    if (printed) si.hStdOutput = printed;
    wchar_t *old_locale = NULL;
    if (c_locale) {
        DWORD n = GetEnvironmentVariableW(L"LC_ALL", NULL, 0);
        if (n) {
            old_locale = malloc(n * sizeof *old_locale);
            if (!old_locale || GetEnvironmentVariableW(L"LC_ALL", old_locale, n) >= n) {
                free(old_locale);
                if (redirected) CloseHandle(redirected);
                if (printed) CloseHandle(printed);
                free(cwd);
                free(block);
                return 127;
            }
        }
        SetEnvironmentVariableW(L"LC_ALL", L"C");
    }
    PROCESS_INFORMATION process;
    BOOL started = CreateProcessW(image, line, NULL, NULL, TRUE, env ? CREATE_UNICODE_ENVIRONMENT : 0,
                                  block, cwd, &si, &process);
    DWORD error = GetLastError();
    if (c_locale) SetEnvironmentVariableW(L"LC_ALL", old_locale);
    free(old_locale);
    if (redirected) CloseHandle(redirected);
    if (printed) CloseHandle(printed);
    free(cwd);
    free(block);
    if (!started) {
        fprintf(log ? log : stderr, "[wind] cannot start %s (Windows error %lu)\n", args[0], (unsigned long)error);
        if (log) fflush(log);
        return 127;
    }
    DWORD status = 127;
    if (WaitForSingleObject(process.hProcess, INFINITE) == WAIT_OBJECT_0)
        GetExitCodeProcess(process.hProcess, &status);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return (int)status;
}
#else
FILE *wind_temp_stream(void) { return tmpfile(); }

int wind_scratch_dir(char out[WIND_PATH_CAP]) {
    const char *parent = getenv("TMPDIR");
    if (!parent || parent[0] != '/') parent = "/tmp";
    int n = snprintf(out, WIND_PATH_CAP, "%s/wind-run-XXXXXX", parent);
    return n >= 0 && n < WIND_PATH_CAP && mkdtemp(out) != NULL;
}

void wind_scratch_clean(const char *dir, const char *source, const char *app) {
    if (source) unlink(source);
    if (app) unlink(app);
    rmdir(dir);
}

extern char **environ;

static int spawn(char *const args[], FILE *log, int c_locale, FILE *output,
                 const char *directory, char *const env[]) {
    pid_t child = fork();
    if (child < 0) { perror("fork"); return 127; }
    if (child == 0) {
        if (log && dup2(fileno(log), STDERR_FILENO) < 0) _exit(127);
        if (output && dup2(fileno(output), STDOUT_FILENO) < 0) _exit(127);
        if (directory && chdir(directory) != 0) _exit(127);
        if (env) environ = (char **)env;
        if (c_locale && setenv("LC_ALL", "C", 1) != 0) _exit(127);
        execvp(args[0], args);
        perror(args[0]);
        _exit(127);
    }
    int status;
    while (waitpid(child, &status, 0) < 0) {
        if (errno == EINTR) continue;
        perror("waitpid");
        return 127;
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 127;
}
#endif

int wind_spawn(char *const args[], FILE *log, int c_locale) {
    return spawn(args, log, c_locale, NULL, NULL, NULL);
}

int wind_spawn_env(char *const args[], FILE *output, const char *directory, char *const env[]) {
    return spawn(args, NULL, 0, output, directory, env);
}
