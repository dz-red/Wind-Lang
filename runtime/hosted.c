// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.

#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "hosted.h"
#include "hosted_clock.h"
#include "hosted_alloc.h"
#include "memcheck.h"
#include "hosted_control.h"
#include "hosted_numeric.h"
#include "wind_path.h"
#include <errno.h>
#include <float.h>
#include <locale.h>
#ifdef __APPLE__
#include <xlocale.h>
#endif
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifndef _WIN32
#include <sys/types.h>
#ifdef WIND_THREADS
#include <poll.h>
#include <fcntl.h>
#endif
#include <unistd.h>
#else
#include <windows.h>
#include <io.h>
#endif

#ifdef WIND_THREADS
#include "hosted_thread.h"
#include "hosted_sync.h"
static WindLock input_lock = WIND_LOCK_INIT;
static void input_unlock(void *lock) { wind_unlock(lock); }
#ifdef _WIN32
#define HOSTED_FILE_IO(operation) ({ wind_thread_begin_io(); __auto_type result = WIND_BLOCKING(operation); \
                                     wind_thread_end_io(); result; })
#else
#define HOSTED_FILE_IO(operation) WIND_BLOCKING(operation)
#endif

static int input_char(void) {
    wind_thread_check_stop();
#ifdef _WIN32
    wind_thread_begin_io();
    int result = WIND_BLOCKING(fgetc(stdin));
    wind_thread_end_io();
    wind_thread_check_stop();
    return result;
#else
    for (;;) {
        int available = wind_thread_poll(STDIN_FILENO, POLLIN, -1);
        if (available < 0 && errno == EINTR) continue;
        if (available < 0) _wt_throw("console.input: poll failed");
        if (!available) continue;
        unsigned char ch;
        ssize_t got = WIND_BLOCKING(read(STDIN_FILENO, &ch, 1));
        if (got < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (got < 0) _wt_throw("console.input: read failed");
        return got ? ch : EOF;
    }
#endif
}
#else
#define HOSTED_FILE_IO(operation) (operation)
#endif

#ifdef _WIN32
void _wc_console_init(void) {
    SetConsoleOutputCP(CP_UTF8);
}
#endif

void _wc_output(int error, const char *format, ...) {
    va_list args;
    va_start(args, format);
    int written = WIND_BLOCKING(vfprintf(error ? stderr : stdout, format, args));
    va_end(args);
    if (written < 0) _wt_throw(error ? "console.error: write failed" : "console: write failed");
}

void _wc_flush(void) {
    if (WIND_BLOCKING(fflush(stdout))) _wt_throw("console.flush: write failed");
}

char *_wc_input(const char *prompt) {
#ifdef WIND_THREADS
    wind_thread_check_stop();
    while (!wind_try_lock(&input_lock)) wind_thread_sleep_ms(2);
    WIND_CLEANUP(input_guard, input_unlock, &input_lock);
#endif
    if (prompt) _wc_output(0, "%s", prompt);
    _wc_flush();
    WindTextBuffer line = {0};
    int invalid = 0;
    for (;;) {
#ifdef WIND_THREADS
        int ch = input_char();
#else
        int ch = fgetc(stdin);
#endif
        if (ch == EOF) {
            if (ferror(stdin)) {
                int interrupted = errno == EINTR;
                clearerr(stdin);
                if (interrupted) continue;
                _wt_throw("console.input: read failed");
            }
            if (!line.n && !invalid) _wt_throw("console.input: end of file");
            break;
        }
        if (ch == '\n') {
            if (line.n && line.p[line.n - 1] == '\r') line.n--;
            break;
        }
        /* Дочитываем строку, чтобы следующий input начинался с новой. */
        if (!ch) invalid = 1;
        if (!invalid) wind_text_char(&line, (char)ch);
    }
    if (invalid) _wt_throw("console.input: embedded NUL");
    wind_text_char(&line, '\0');
    return line.p;
}

char *_wc_read(void) { return _wc_input(NULL); }

void _wc_clear(void) {
#ifdef _WIN32
    HANDLE handle = (HANDLE)_get_osfhandle(_fileno(stdout));
    CONSOLE_SCREEN_BUFFER_INFO info;
    if (!GetConsoleScreenBufferInfo(handle, &info)) return;
    _wc_flush();
    DWORD count = (DWORD)info.dwSize.X * (DWORD)info.dwSize.Y, written;
    COORD start = {0, 0};
    if (!FillConsoleOutputCharacterW(handle, L' ', count, start, &written) || written != count ||
        !FillConsoleOutputAttribute(handle, info.wAttributes, count, start, &written) || written != count ||
        !SetConsoleCursorPosition(handle, start)) _wt_throw("console.clear: terminal error");
#else
    const char *term = getenv("TERM");
    if (!isatty(STDOUT_FILENO) || !term || !*term || !strcmp(term, "dumb")) return;
    _wc_output(0, "\033[2J\033[H");
    _wc_flush();
#endif
}

char *wstr_cat(const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    if (la >= SIZE_MAX - lb) _wt_fatal("string is too large");
    char *r = wind_str_alloc(la + lb + 1);
    memcpy(r, a, la);
    memcpy(r + la, b, lb + 1);
    return r;
}

char *wstr_build(const char *fmt, ...) {
    va_list a, b;
    va_start(a, fmt);
    va_copy(b, a);
    int n = vsnprintf(NULL, 0, fmt, a);
    va_end(a);
    if (n < 0) { va_end(b); _wt_fatal("cannot format string"); }
    char *r = wind_str_alloc((size_t)n + 1);
    vsnprintf(r, (size_t)n + 1, fmt, b);
    va_end(b);
    return r;
}

char *wstr_from_int(long value) { return wstr_build("%ld", value); }
char *wstr_from_frac(double value) { return wstr_build("%g", value); }
int wstr_to_int(const char *text) {
    int32_t result;
    if (!wind_parse_int32(text, &result)) _wt_throw("invalid or out-of-range integer string");
    return result;
}

int wfrac_to_int(double value) {
    int32_t result;
    if (!wind_frac_to_int32(value, &result)) _wt_throw("frac to int conversion out of range");
    return result;
}
int wind_parse_frac64(const char *text, double *out) {
    if (!text) return 0;
    char *end;
#ifdef _WIN32
    _locale_t locale = _create_locale(LC_NUMERIC, "C");
#else
    locale_t locale = newlocale(LC_NUMERIC_MASK, "C", (locale_t)0);
#endif
    if (!locale) _wt_fatal("cannot create numeric locale");
    errno = 0;
#ifdef _WIN32
    double value = _strtod_l(text, &end, locale);
#else
    double value = strtod_l(text, &end, locale);
#endif
    int overflow = errno == ERANGE && (!isfinite(value) || fabs(value) >= DBL_MAX);
#ifdef _WIN32
    _free_locale(locale);
#else
    freelocale(locale);
#endif
    if (end == text || overflow) return 0;
    while (wind_int_space(*end)) ++end;
    if (*end) return 0;
    *out = value;
    return 1;
}

double wstr_to_frac(const char *text) {
    double result;
    if (!wind_parse_frac64(text, &result)) _wt_throw("invalid or out-of-range fractional string");
    return result;
}

#ifdef WIND_USE_BOEHM
char *wstr_at(const char *text, int index) {
    if (!text || index < 0 || (size_t)index >= strlen(text)) {
        fprintf(stderr, "str index %d out of range\n", index);
        exit(1);
    }
    char *r = wind_str_alloc(2);
    r[0] = text[index];
    r[1] = 0;
    return r;
}
#endif

int _wtime_now(void) {
    intmax_t seconds = time(NULL);
    if (seconds < INT32_MIN || seconds > INT32_MAX) _wt_throw("time.now: Unix seconds out of range for int");
    return (int)seconds;
}

double _wtime_clock(void) {
    uint64_t ns = wind_monotonic_ns();
    return ns == WIND_CLOCK_UNAVAILABLE ? 0 : (double)ns / WIND_NS_PER_SECOND;
}

static void sleep_interval(double seconds) {
#ifdef _WIN32
    if (!isfinite(seconds) || seconds < 0 || seconds > 2147483647.0) return;
    while (seconds >= 86400.0) {
        Sleep(86400000);
        seconds -= 86400.0;
    }
    Sleep((DWORD)ceil(seconds * 1000.0));
#else
    struct timespec ts;
    ts.tv_sec = (time_t)seconds;
    ts.tv_nsec = (long)((seconds - (double)ts.tv_sec) * 1e9);
    nanosleep(&ts, NULL);
#endif
}

void _wtime_sleep(double seconds) {
#ifdef WIND_THREADS
    if (!isfinite(seconds) || seconds < 0 || seconds > 2147483647.0) return;
    if (wind_thread_id() == 1) {
        (void)WIND_BLOCKING((sleep_interval(seconds), 0));
        return;
    }
    while (seconds > 86400.0) {
        wind_thread_sleep_ms(86400000);
        seconds -= 86400.0;
    }
    wind_thread_sleep_ms((unsigned)ceil(seconds * 1000.0));
#else
    sleep_interval(seconds);
#endif
}

static void release_file(void *file) { WIND_MC_CLOSE("file", file); WIND_BLOCKING(fclose(file)); }

static int finish_file(WindCleanup *guard, FILE *file) {
    wind_cleanup_disarm(guard);
    WIND_MC_CLOSE("file", file);
    return WIND_BLOCKING(fclose(file));
}

static FILE *open_file(const char *path, const char *mode) {
#if defined(WIND_THREADS) && !defined(_WIN32)
    int flags = mode[0] == 'r' ? O_RDONLY : O_CREAT | O_WRONLY |
                                  (mode[0] == 'a' ? O_APPEND : O_TRUNC);
    int fd = WIND_BLOCKING(open(path, flags | O_NONBLOCK | O_CLOEXEC, 0666));
    if (fd < 0) return NULL;
    FILE *file = fdopen(fd, mode);
    if (!file) close(fd);
    return file;
#else
    return HOSTED_FILE_IO(wind_fopen(path, mode));
#endif
}

char *_wf_read(const char *path) {
#ifdef WIND_THREADS
    wind_thread_check_stop();
#endif
    FILE *f = open_file(path, "rb");
#ifdef WIND_THREADS
    if (!f) wind_thread_check_stop();
#endif
    if (!f) _wt_throw("file.read: cannot open file");
    WIND_MC_OPEN("file", f);
    WIND_CLEANUP(guard, release_file, f);
#ifdef WIND_THREADS
    wind_thread_check_stop();
#endif
#ifdef _WIN32
    int64_t size = _fseeki64(f, 0, SEEK_END) == 0 ? _ftelli64(f) : -1;
    if (size < 0 || _fseeki64(f, 0, SEEK_SET) != 0)
#else
    off_t size = fseeko(f, 0, SEEK_END) == 0 ? ftello(f) : -1;
    if (size < 0 || fseeko(f, 0, SEEK_SET) != 0)
#endif
        _wt_throw("file.read: cannot determine file size");
    if ((uintmax_t)size >= SIZE_MAX) _wt_fatal("file.read: file is too large");
    char *buf = wind_str_alloc((size_t)size + 1);
    buf[HOSTED_FILE_IO(fread(buf, 1, (size_t)size, f))] = 0;
#ifdef WIND_THREADS
    wind_thread_check_stop();
#endif
    int read_error = ferror(f);
    if (finish_file(&guard, f) != 0 || read_error) _wt_throw("file.read: cannot read file");
    return buf;
}

static void write_file(const char *path, const char *text, const char *mode, const char *operation) {
#ifdef WIND_THREADS
    wind_thread_check_stop();
#endif
    FILE *f = open_file(path, mode);
    const char *failure = operation[0] == 'w' ? "file.write: cannot write file" : "file.append: cannot write file";
    if (!f) _wt_throw(failure);
    WIND_MC_OPEN("file", f);
    WIND_CLEANUP(guard, release_file, f);
    int write_error = text && HOSTED_FILE_IO(fputs(text, f)) == EOF;
#ifdef WIND_THREADS
    wind_thread_check_stop();
#endif
    if (finish_file(&guard, f) != 0 || write_error) _wt_throw(failure);
}

void _wf_write(const char *path, const char *text) { write_file(path, text, "w", "write"); }
void _wf_append(const char *path, const char *text) { write_file(path, text, "a", "append"); }

int _wf_exists(const char *path) {
    FILE *f = wind_fopen(path, "r");
    if (!f) return 0;
    WIND_MC_OPEN("file", f);
    release_file(f);
    return 1;
}
