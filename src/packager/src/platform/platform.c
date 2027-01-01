// SPDX-License-Identifier: GPL-3.0-only
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#elif defined(__linux__)
#define _GNU_SOURCE
#elif !defined(_WIN32)
#define _XOPEN_SOURCE 700
#endif
#include "internal.h"
#include "wind_path.h"
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

WpkStatus wpk_error(WpkError *error, const char *format, ...) {
    if (!error) return WPK_ERROR;
    va_list args;
    va_start(args, format);
    vsnprintf(error->text, sizeof error->text, format, args);
    va_end(args);
    return WPK_ERROR;
}

static int separator(char c) {
#ifdef _WIN32
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

static size_t root_length(const char *p) {
#ifdef _WIN32
    if (p[0] && p[1] == ':' && separator(p[2])) return 3;
    if (separator(p[0]) && separator(p[1])) {
        size_t i = 2;
        while (p[i] && !separator(p[i])) ++i;
        if (p[i]) ++i;
        while (p[i] && !separator(p[i])) ++i;
        return i;
    }
    return 0;
#else
    return p[0] == '/' ? 1 : 0;
#endif
}

int wpk_absolute(const char *path) { return path && root_length(path) != 0; }

const char *wpk_leaf(const char *path) {
    const char *leaf = path;
    for (const char *p = path; *p; ++p)
        if (separator(*p)) leaf = p + 1;
    return leaf;
}

int wpk_parent(char path[WPK_PATH]) {
    size_t root = root_length(path), n = strlen(path);
    if (n <= root) return 0;
    while (n > root && !separator(path[n - 1])) --n;
    while (n > root && separator(path[n - 1])) --n;
    path[n] = '\0';
    return n != 0;
}

int wpk_join(char out[WPK_PATH], const char *base, const char *suffix) {
    size_t n = strlen(base);
    int written = snprintf(out, WPK_PATH, "%s%s%s", base, n && !separator(base[n - 1]) ? "/" : "", suffix);
    return written >= 0 && written < WPK_PATH;
}

static unsigned char lower(unsigned char c) { return c >= 'A' && c <= 'Z' ? c + 'a' - 'A' : c; }

int wpk_case_order(const char *a, const char *b) {
    while (*a && lower(*a) == lower(*b)) { ++a; ++b; }
    return (int)lower(*a) - lower(*b);
}

int wpk_component(const char *name) {
    size_t n = strlen(name);
    if (!n || n > 255 || name[n - 1] == '.' || name[n - 1] == ' ') return 0;
    for (size_t i = 0; i < n; ++i)
        if ((unsigned char)name[i] < 32 || (unsigned char)name[i] > 126 ||
            strchr("/\\:\"<>|?*", name[i])) return 0;
    size_t stem = strcspn(name, ".");
    while (stem && name[stem - 1] == ' ') --stem;
    char device[8] = {0};
    if (stem >= sizeof device) return 1;
    for (size_t i = 0; i < stem; ++i) device[i] = lower(name[i]);
    if (!strcmp(device, "con") || !strcmp(device, "prn") || !strcmp(device, "aux") ||
        !strcmp(device, "nul") || !strcmp(device, "conin$") || !strcmp(device, "conout$")) return 0;
    return !(stem == 4 && device[3] >= '0' && device[3] <= '9' &&
             (!memcmp(device, "com", 3) || !memcmp(device, "lpt", 3)));
}

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>

int wpk_path_equal(const char *a, const char *b) {
    wchar_t *left = wind_path_wide(a), *right = wind_path_wide(b);
    if (left) for (wchar_t *p = left; *p; ++p) if (*p == L'\\') *p = L'/';
    if (right) for (wchar_t *p = right; *p; ++p) if (*p == L'\\') *p = L'/';
    int equal = left && right && CompareStringOrdinal(left, -1, right, -1, TRUE) == CSTR_EQUAL;
    free(left); free(right);
    return equal;
}

WpkFileKind wpk_kind(const char *path) {
    wchar_t *wide = wind_path_wide(path);
    if (!wide) return WPK_IO;
    DWORD attrs = GetFileAttributesW(wide), code = GetLastError();
    free(wide);
    if (attrs == INVALID_FILE_ATTRIBUTES)
        return code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND ? WPK_ABSENT : WPK_IO;
    if (attrs & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) return WPK_UNSAFE;
    return attrs & FILE_ATTRIBUTE_DIRECTORY ? WPK_DIR : WPK_FILE;
}

WpkStatus wpk_fullpath(const char *path, char out[WPK_PATH], WpkError *error) {
    wchar_t *input = wind_path_wide(path), wide[WPK_PATH];
    DWORD n = input ? GetFullPathNameW(input, WPK_PATH, wide, NULL) : 0;
    free(input);
    char *utf8 = n && n < WPK_PATH ? wind_path_utf8(wide) : NULL;
    if (!utf8 || strlen(utf8) >= WPK_PATH) {
        free(utf8);
        return wpk_error(error, "Cannot resolve path: %s", path);
    }
    strcpy(out, utf8);
    free(utf8);
    size_t root = root_length(out), length = strlen(out);
    while (length > root && separator(out[length - 1])) out[--length] = '\0';
    return WPK_OK;
}

WpkStatus wpk_directory_path(const char *path, char out[WPK_PATH], WpkError *error) {
    return wpk_fullpath(path, out, error);
}

static int make_dir(const char *path) {
    wchar_t *wide = wind_path_wide(path);
    int ok = wide && CreateDirectoryW(wide, NULL);
    free(wide);
    return ok;
}

static FILE *open_file(const char *path, int write) {
    wchar_t *wide = wind_path_wide(path);
    HANDLE file = wide ? CreateFileW(wide, write ? GENERIC_WRITE : GENERIC_READ,
                                     FILE_SHARE_READ | FILE_SHARE_DELETE, NULL,
                                     write ? CREATE_NEW : OPEN_EXISTING,
                                     FILE_FLAG_OPEN_REPARSE_POINT, NULL) : INVALID_HANDLE_VALUE;
    free(wide);
    if (file == INVALID_HANDLE_VALUE) return NULL;
    BY_HANDLE_FILE_INFORMATION info;
    if (GetFileType(file) != FILE_TYPE_DISK || !GetFileInformationByHandle(file, &info) ||
        info.nNumberOfLinks != 1 ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) {
        CloseHandle(file);
        return NULL;
    }
    int fd = _open_osfhandle((intptr_t)file, _O_BINARY | _O_NOINHERIT | (write ? _O_WRONLY : _O_RDONLY));
    if (fd < 0) { CloseHandle(file); return NULL; }
    FILE *stream = _fdopen(fd, write ? "wb" : "rb");
    if (!stream) _close(fd);
    return stream;
}

static unsigned long process_id(void) { return GetCurrentProcessId(); }

int wpk_publish(const char *from, const char *to, int replace) {
    wchar_t *a = wind_path_wide(from), *b = wind_path_wide(to);
    int ok = a && b && MoveFileExW(a, b, MOVEFILE_WRITE_THROUGH | (replace ? MOVEFILE_REPLACE_EXISTING : 0));
    free(a); free(b);
    return ok;
}

void wpk_remove(const char *path, int directory) {
    wchar_t *wide = wind_path_wide(path);
    if (wide) {
        if (directory) RemoveDirectoryW(wide);
        else DeleteFileW(wide);
    }
    free(wide);
}

int wpk_flush(FILE *stream) { return !fflush(stream) && !_commit(_fileno(stream)); }

static WpkStatus lock_mode(const char *path, WpkLock *lock, int writer, WpkError *error) {
    wchar_t *wide = wind_path_wide(path);
    HANDLE file = wide ? CreateFileW(wide, GENERIC_READ | (writer ? GENERIC_WRITE : 0),
                                    FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, writer ? OPEN_ALWAYS : OPEN_EXISTING,
                                    FILE_FLAG_OPEN_REPARSE_POINT, NULL) : INVALID_HANDLE_VALUE;
    free(wide);
    if (file == INVALID_HANDLE_VALUE) return wpk_error(error, "Cannot open lock: %s", path);
    OVERLAPPED range = {0};
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(file, &info) || info.nNumberOfLinks != 1 ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        !LockFileEx(file, writer ? LOCKFILE_EXCLUSIVE_LOCK : 0, 0, 1, 0, &range)) {
        CloseHandle(file);
        return wpk_error(error, "Cannot acquire lock: %s", path);
    }
    lock->handle = file;
    return WPK_OK;
}

void wpk_unlock(WpkLock *lock) { CloseHandle(lock->handle); }

static WpkFileKind win_entry(const char *path, int directory, HANDLE *out) {
    wchar_t *wide = wind_path_wide(path);
    if (!wide) return WPK_IO;
    HANDLE handle;
    DWORD code = ERROR_SUCCESS;
    /* Ждём только временный конфликт доступа, не разрешая запись или переименование. */
    for (DWORD delay = 1; ; delay *= 2) {
        handle = CreateFileW(wide, directory ? FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES : GENERIC_READ,
                             FILE_SHARE_READ, NULL, OPEN_EXISTING,
                             FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL);
        if (handle != INVALID_HANDLE_VALUE) break;
        code = GetLastError();
        if (code != ERROR_SHARING_VIOLATION || delay > 128) break;
        Sleep(delay);
    }
    free(wide);
    if (handle == INVALID_HANDLE_VALUE)
        return code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND ? WPK_ABSENT : WPK_IO;
    BY_HANDLE_FILE_INFORMATION info;
    WpkFileKind kind = WPK_UNSAFE;
    if (GetFileType(handle) == FILE_TYPE_DISK && GetFileInformationByHandle(handle, &info) &&
        !(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE))) {
        if (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) kind = WPK_DIR;
        else if (info.nNumberOfLinks == 1) kind = WPK_FILE;
    }
    if (kind == WPK_DIR || kind == WPK_FILE) *out = handle;
    else CloseHandle(handle);
    return kind;
}

void wpk_dir_close(WpkDir *dir) {
    if (dir->handle) CloseHandle(dir->handle);
    while (dir->count) CloseHandle(dir->ancestors[--dir->count]);
    free(dir->ancestors);
}

WpkStatus wpk_dir_open(const char *path, WpkDir *dir, WpkError *error) {
    *dir = (WpkDir){0};
    if (!*path) return wpk_error(error, "Expected a package directory");
    if (wpk_fullpath(path, dir->path, error) != WPK_OK) return WPK_ERROR;
    size_t root = root_length(dir->path), length = strlen(dir->path);
    dir->ancestors = calloc(length / 2 + 2, sizeof *dir->ancestors);
    if (dir->ancestors && root) {
        /* Префиксы нельзя переименовать или превратить в reparse point. */
        for (size_t n = root; n <= length; ++n) {
            if (n != length && !separator(dir->path[n])) continue;
            char saved = dir->path[n];
            dir->path[n] = '\0';
            HANDLE handle;
            WpkFileKind kind = win_entry(dir->path, 1, &handle);
            dir->path[n] = saved;
            if (kind != WPK_DIR) {
                if (kind == WPK_FILE) CloseHandle(handle);
                break;
            }
            if (n == length) {
                dir->handle = handle;
                return WPK_OK;
            }
            dir->ancestors[dir->count++] = handle;
        }
    }
    wpk_dir_close(dir);
    return wpk_error(error, "Cannot open directory without following links: %s", path);
}

WpkFileKind wpk_dir_entry(const WpkDir *dir, const char *name, WpkDir *child, FILE **stream) {
    *child = (WpkDir){0};
    *stream = NULL;
    if (!wpk_component(name) || !wpk_join(child->path, dir->path, name)) return WPK_UNSAFE;
    HANDLE handle;
    WpkFileKind kind = win_entry(child->path, 0, &handle);
    if (kind == WPK_DIR) child->handle = handle;
    if (kind == WPK_FILE) {
        int fd = _open_osfhandle((intptr_t)handle, _O_RDONLY | _O_BINARY | _O_NOINHERIT);
        if (fd < 0) CloseHandle(handle);
        else if (!(*stream = _fdopen(fd, "rb"))) _close(fd);
        if (!*stream) return WPK_IO;
    }
    return kind;
}

int wpk_dir_create(const WpkDir *dir, const char *name, WpkDir *child) {
    *child = (WpkDir){0};
    if (!wpk_component(name) || !wpk_join(child->path, dir->path, name) || !make_dir(child->path)) return 0;
    HANDLE handle;
    WpkFileKind kind = win_entry(child->path, 1, &handle);
    if (kind == WPK_DIR) child->handle = handle;
    else if (kind == WPK_FILE) CloseHandle(handle);
    return kind == WPK_DIR;
}

FILE *wpk_dir_write(const WpkDir *dir, const char *name) {
    char path[WPK_PATH];
    return wpk_component(name) && wpk_join(path, dir->path, name) ? wpk_open_new(path) : NULL;
}

/* Win32 не предоставляет эквивалент fsync каталога; публикация использует WRITE_THROUGH. */
int wpk_dir_sync(const WpkDir *dir) { (void)dir; return 1; }

int wpk_dir_same(const WpkDir *a, const WpkDir *b) {
    BY_HANDLE_FILE_INFORMATION x, y;
    return GetFileInformationByHandle(a->handle, &x) && GetFileInformationByHandle(b->handle, &y) &&
           x.dwVolumeSerialNumber == y.dwVolumeSerialNumber &&
           x.nFileIndexHigh == y.nFileIndexHigh && x.nFileIndexLow == y.nFileIndexLow;
}
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif
#include <unistd.h>

int wpk_path_equal(const char *a, const char *b) { return !strcmp(a, b); }

WpkFileKind wpk_kind(const char *path) {
    struct stat s;
    if (lstat(path, &s)) return errno == ENOENT ? WPK_ABSENT : WPK_IO;
    if (S_ISDIR(s.st_mode)) return WPK_DIR;
    return S_ISREG(s.st_mode) ? WPK_FILE : WPK_UNSAFE;
}

WpkStatus wpk_fullpath(const char *path, char out[WPK_PATH], WpkError *error) {
    char *resolved = realpath(path, NULL);
    if (!resolved || strlen(resolved) >= WPK_PATH) {
        free(resolved);
        return wpk_error(error, "Cannot resolve path: %s", path);
    }
    strcpy(out, resolved);
    free(resolved);
    return WPK_OK;
}

WpkStatus wpk_directory_path(const char *path, char out[WPK_PATH], WpkError *error) {
    char candidate[WPK_PATH], tail[WPK_PATH] = "";
    if (wpk_absolute(path)) {
        if (strlen(path) >= sizeof candidate) return wpk_error(error, "Directory path is too long");
        strcpy(candidate, path);
    } else {
        char cwd[WPK_PATH];
        if (!getcwd(cwd, sizeof cwd) || !wpk_join(candidate, cwd, path))
            return wpk_error(error, "Cannot resolve directory: %s", path);
    }
    size_t n = strlen(candidate);
    while (n > 1 && candidate[n - 1] == '/') candidate[--n] = '\0';
    for (;;) {
        char *base = realpath(candidate, NULL);
        if (base) {
            int ok = wpk_join(out, base, tail);
            free(base);
            if (ok) {
                n = strlen(out);
                if (n > 1 && out[n - 1] == '/') out[n - 1] = '\0';
                return WPK_OK;
            }
            break;
        }
        const char *leaf = wpk_leaf(candidate);
        char prefix[WPK_PATH];
        if (errno != ENOENT || !*leaf || !strcmp(leaf, "..") ||
            !wpk_join(prefix, leaf, tail) || !wpk_parent(candidate)) break;
        strcpy(tail, prefix);
    }
    return wpk_error(error, "Cannot resolve directory: %s", path);
}

static int make_dir(const char *path) { return mkdir(path, 0700) == 0; }

static FILE *open_file(const char *path, int write) {
    int flags = O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
    int fd = open(path, flags | (write ? O_WRONLY | O_CREAT | O_EXCL : O_RDONLY), 0600);
    if (fd < 0) return NULL;
    struct stat s;
    if (fstat(fd, &s) || !S_ISREG(s.st_mode) || s.st_nlink != 1) { close(fd); return NULL; }
    FILE *stream = fdopen(fd, write ? "wb" : "rb");
    if (!stream) close(fd);
    return stream;
}

static unsigned long process_id(void) { return (unsigned long)getpid(); }

int wpk_publish(const char *from, const char *to, int replace) {
    if (replace) return rename(from, to) == 0;
#if defined(__linux__)
    const unsigned no_replace = 1;
    return syscall(SYS_renameat2, AT_FDCWD, from, AT_FDCWD, to, no_replace) == 0;
#elif defined(__APPLE__)
    return renamex_np(from, to, RENAME_EXCL) == 0;
#else
    errno = ENOTSUP;
    return 0;
#endif
}

void wpk_remove(const char *path, int directory) {
    if (directory) rmdir(path);
    else unlink(path);
}

int wpk_flush(FILE *stream) { return !fflush(stream) && !fsync(fileno(stream)); }

static WpkStatus lock_mode(const char *path, WpkLock *lock, int writer, WpkError *error) {
    int fd = open(path, O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | (writer ? O_CREAT | O_RDWR : O_RDONLY), 0600);
    if (fd < 0) return wpk_error(error, "Cannot open lock: %s", path);
    struct stat s;
    if (fstat(fd, &s) || !S_ISREG(s.st_mode) || s.st_nlink != 1 || flock(fd, writer ? LOCK_EX : LOCK_SH)) {
        close(fd);
        return wpk_error(error, "Cannot acquire lock: %s", path);
    }
    lock->fd = fd;
    return WPK_OK;
}

void wpk_unlock(WpkLock *lock) { close(lock->fd); }

void wpk_dir_close(WpkDir *dir) { close(dir->fd); }

WpkStatus wpk_dir_open(const char *path, WpkDir *dir, WpkError *error) {
    const int flags = O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW;
    if (!*path) return wpk_error(error, "Expected a package directory");
    const char *original = path;
    int fd = open(wpk_absolute(path) ? "/" : ".", flags);
    while (fd >= 0 && *path) {
        size_t n = strcspn(path, "/");
        if (n) {
            char name[256];
            int next = -1;
            if (n < sizeof name) {
                memcpy(name, path, n);
                name[n] = '\0';
                next = openat(fd, name, flags);
            }
            close(fd);
            fd = next;
        }
        path += n;
        if (*path) ++path;
    }
    dir->fd = fd;
    return fd >= 0 ? WPK_OK : wpk_error(error, "Cannot open directory without following links: %s", original);
}

WpkFileKind wpk_dir_entry(const WpkDir *dir, const char *name, WpkDir *child, FILE **stream) {
    *stream = NULL;
    if (!wpk_component(name)) return WPK_UNSAFE;
    struct stat before, after;
    if (fstatat(dir->fd, name, &before, AT_SYMLINK_NOFOLLOW))
        return errno == ENOENT ? WPK_ABSENT : WPK_IO;
    int directory = S_ISDIR(before.st_mode);
    if (!directory && (!S_ISREG(before.st_mode) || before.st_nlink != 1)) return WPK_UNSAFE;
    int fd = openat(dir->fd, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK |
                    (directory ? O_DIRECTORY : 0));
    if (fd < 0) return WPK_IO;
    if (fstat(fd, &after) || after.st_dev != before.st_dev || after.st_ino != before.st_ino ||
        (directory ? !S_ISDIR(after.st_mode) : !S_ISREG(after.st_mode) || after.st_nlink != 1)) {
        close(fd);
        return WPK_UNSAFE;
    }
    if (directory) {
        child->fd = fd;
        return WPK_DIR;
    }
    *stream = fdopen(fd, "rb");
    if (*stream) return WPK_FILE;
    close(fd);
    return WPK_IO;
}

int wpk_dir_create(const WpkDir *dir, const char *name, WpkDir *child) {
    if (!wpk_component(name) || mkdirat(dir->fd, name, 0700)) return 0;
    child->fd = openat(dir->fd, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_DIRECTORY);
    return child->fd >= 0;
}

FILE *wpk_dir_write(const WpkDir *dir, const char *name) {
    if (!wpk_component(name)) return NULL;
    int fd = openat(dir->fd, name, O_WRONLY | O_CLOEXEC | O_NOFOLLOW | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return NULL;
    FILE *stream = fdopen(fd, "wb");
    if (!stream) close(fd);
    return stream;
}

int wpk_dir_sync(const WpkDir *dir) { return !fsync(dir->fd); }

int wpk_dir_same(const WpkDir *a, const WpkDir *b) {
    struct stat x, y;
    return !fstat(a->fd, &x) && !fstat(b->fd, &y) && x.st_dev == y.st_dev && x.st_ino == y.st_ino;
}
#endif

WpkStatus wpk_lock(const char *path, WpkLock *lock, WpkError *error) { return lock_mode(path, lock, 1, error); }
WpkStatus wpk_lock_read(const char *path, WpkLock *lock, WpkError *error) { return lock_mode(path, lock, 0, error); }

int wpk_sync_directory(const char *path) {
    WpkDir dir;
    WpkError error;
    if (wpk_dir_open(path, &dir, &error) != WPK_OK) return 0;
    int ok = wpk_dir_sync(&dir);
    wpk_dir_close(&dir);
    return ok;
}

FILE *wpk_open_read(const char *path) { return open_file(path, 0); }
FILE *wpk_open_new(const char *path) { return open_file(path, 1); }

WpkStatus wpk_mkdirs(const char *path, WpkError *error) {
    char part[WPK_PATH];
    size_t length = strlen(path), root = root_length(path);
    if (!length || length >= sizeof part) return wpk_error(error, "Directory path is too long");
    memcpy(part, path, length + 1);
    for (size_t n = root; n <= length; ++n) {
        if (!n || (part[n] && !separator(part[n]))) continue;
        char saved = part[n];
        part[n] = '\0';
        WpkFileKind kind = wpk_kind(part);
        if (kind != WPK_DIR) {
            if (kind != WPK_ABSENT || (!make_dir(part) && wpk_kind(part) != WPK_DIR))
                return wpk_error(error, "Cannot create directory: %s", part);
            char parent[WPK_PATH];
            strcpy(parent, part);
            if (!wpk_parent(parent) || !wpk_sync_directory(parent))
                return wpk_error(error, "Cannot synchronize parent of directory: %s", part);
        }
        part[n] = saved;
    }
    return WPK_OK;
}

WpkStatus wpk_stage_directory(const char *parent, char out[WPK_PATH], WpkError *error) {
    for (unsigned i = 0; i < 128; ++i) {
        char name[64];
        snprintf(name, sizeof name, ".stage-%lu-%u", process_id(), i);
        if (!wpk_join(out, parent, name)) break;
        if (make_dir(out)) return WPK_OK;
        if (wpk_kind(out) != WPK_DIR) break;
    }
    out[0] = '\0';
    return wpk_error(error, "Cannot create staging directory in %s", parent);
}

static int add_name(WpkNames *names, size_t *capacity, const char *name) {
    if (!strcmp(name, ".") || !strcmp(name, "..")) return 1;
    if (names->count == *capacity) {
        if (*capacity >= WPK_MAX_ENTRIES) return 0;
        size_t cap = *capacity ? *capacity * 2 : 32;
        char **items = realloc(names->items, cap * sizeof *items);
        if (!items) return 0;
        names->items = items;
        *capacity = cap;
    }
    char *copy = malloc(strlen(name) + 1);
    if (!copy) return 0;
    strcpy(copy, name);
    names->items[names->count++] = copy;
    return 1;
}

WpkStatus wpk_dir_list(const WpkDir *directory, WpkNames *names, WpkError *error) {
    size_t capacity = 0;
    int ok = 0;
    *names = (WpkNames){0};
#ifdef _WIN32
    char pattern[WPK_PATH];
    if (!wpk_join(pattern, directory->path, "*")) return wpk_error(error, "Directory path is too long");
    wchar_t *wide = wind_path_wide(pattern);
    WIN32_FIND_DATAW data;
    HANDLE dir = wide ? FindFirstFileW(wide, &data) : INVALID_HANDLE_VALUE;
    DWORD code = wide ? GetLastError() : ERROR_INVALID_NAME;
    free(wide);
    if (dir != INVALID_HANDLE_VALUE) {
        do {
            char *name = wind_path_utf8(data.cFileName);
            int added = name && add_name(names, &capacity, name);
            free(name);
            if (!added) goto close_dir;
        } while (FindNextFileW(dir, &data));
        ok = GetLastError() == ERROR_NO_MORE_FILES;
close_dir:
        FindClose(dir);
    } else ok = code == ERROR_FILE_NOT_FOUND;
#else
    int fd = openat(directory->fd, ".", O_RDONLY | O_CLOEXEC | O_DIRECTORY);
    DIR *dir = fd >= 0 ? fdopendir(fd) : NULL;
    if (dir) {
        for (;;) {
            errno = 0;
            struct dirent *entry = readdir(dir);
            if (!entry) { ok = errno == 0; break; }
            if (!add_name(names, &capacity, entry->d_name)) break;
        }
        closedir(dir);
    } else if (fd >= 0) close(fd);
#endif
    if (ok) return WPK_OK;
    wpk_names_free(names);
    return wpk_error(error, "Cannot list package directory");
}

WpkStatus wpk_list(const char *path, WpkNames *names, WpkError *error) {
    WpkDir dir;
    *names = (WpkNames){0};
    if (wpk_dir_open(path, &dir, error) != WPK_OK) return WPK_ERROR;
    WpkStatus status = wpk_dir_list(&dir, names, error);
    wpk_dir_close(&dir);
    return status;
}

void wpk_names_free(WpkNames *names) {
    for (size_t i = 0; i < names->count; ++i) free(names->items[i]);
    free(names->items);
    *names = (WpkNames){0};
}
