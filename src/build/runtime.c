// SPDX-License-Identifier: GPL-3.0-only
#include "build/runtime.h"

#ifdef _WIN64
#include "wind_path.h"
#include "wndpkg/package.h"

#include <string.h>

enum { UCRT_WGC = 100, UCRT_BOEHM = 104, UCRT_INPUTS = 105 };

static const char *resource(unsigned id, DWORD *size) {
    HRSRC entry = FindResourceW(NULL, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10));
    if (!entry || !(*size = SizeofResource(NULL, entry))) return NULL;
    HGLOBAL data = LoadResource(NULL, entry);
    return data ? LockResource(data) : NULL;
}

static int sources_match(const char *directory) {
    DWORD size;
    const char *line = resource(UCRT_INPUTS, &size);
    if (!line) return 0;
    const char *end = line + size;
    while (line < end) {
        const char *next = memchr(line, '\n', (size_t)(end - line));
        if (!next || next - line <= WPK_SHA256 || line[WPK_SHA256 - 1] != ' ' ||
            line[WPK_SHA256] != '*') return 0;
        const char *name = line + WPK_SHA256 + 1;
        int length = (int)(next - name);
        if (length && name[length - 1] == '\r') length--;
        char path[WIND_PATH_CAP], hash[WPK_SHA256];
        int n = snprintf(path, sizeof path, "%s/%.*s", directory, length, name);
        if (n < 0 || (size_t)n >= sizeof path) return 0;
        FILE *input = wind_fopen(path, "rb");
        if (!input) return 0;
        int equal = wpk_digest(input, NULL, hash) && !memcmp(hash, line, WPK_SHA256 - 1);
        fclose(input);
        if (!equal) return 0;
        line = next + 1;
    }
    return 1;
}

static int archive_matches(HANDLE file, const char *archive, DWORD size) {
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(file, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        info.nFileSizeHigh || info.nFileSizeLow != size) return 0;
    char buffer[8192];
    while (size) {
        DWORD read, count = size < sizeof buffer ? size : sizeof buffer;
        if (!ReadFile(file, buffer, count, &read, NULL) || read != count ||
            memcmp(buffer, archive, count)) return 0;
        archive += count;
        size -= count;
    }
    return 1;
}

static int stage_archive(WindHostedRuntime *runtime, const char *archive, DWORD size) {
    wchar_t *directory = wind_path_wide(runtime->directory);
    if (!directory) return 0;
    HANDLE dir = CreateFileW(directory, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    free(directory);
    if (dir == INVALID_HANDLE_VALUE) return 0;
    runtime->directory_handle = dir;
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(dir, &info) || !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) return 0;
    int n = snprintf(runtime->archive, sizeof runtime->archive, "%s/runtime.a", runtime->directory);
    if (n < 0 || (size_t)n >= sizeof runtime->archive) {
        runtime->archive[0] = 0;
        return 0;
    }
    wchar_t *path = wind_path_wide(runtime->archive);
    if (!path) return 0;
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        runtime->archive[0] = 0;
        free(path);
        return 0;
    }
    DWORD written;
    int ok = WriteFile(file, archive, size, &written, NULL) && written == size;
    CloseHandle(file);
    /* Проверяем содержимое под блокировкой, которую держим до завершения линковки. */
    if (ok) file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                               FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    free(path);
    if (!ok || file == INVALID_HANDLE_VALUE) return 0;
    runtime->archive_handle = file;
    return archive_matches(file, archive, size);
}

int wind_hosted_runtime_open(WindHostedRuntime *runtime, const char *sources,
                             const char *cc, int wgc, int memcheck, int threaded) {
    if (memcheck < 0 || memcheck > 3 || (!wgc && memcheck)) return 0;
    DWORD size;
    const char *archive = resource((threaded ? 10 : 0) + (wgc ? UCRT_WGC + memcheck : UCRT_BOEHM), &size);
    if (!archive || !sources_match(sources) || !wind_ucrt_compiler(cc)) return 0;
    if (!wind_scratch_dir(runtime->directory)) {
        runtime->directory[0] = 0;
        return 0;
    }
    if (stage_archive(runtime, archive, size)) return 1;
    wind_hosted_runtime_close(runtime);
    return 0;
}

void wind_hosted_runtime_close(WindHostedRuntime *runtime) {
    if (runtime->archive_handle) CloseHandle(runtime->archive_handle);
    if (runtime->directory_handle) CloseHandle(runtime->directory_handle);
    if (*runtime->directory)
        wind_scratch_clean(runtime->directory, *runtime->archive ? runtime->archive : NULL, NULL);
    runtime->directory[0] = runtime->archive[0] = 0;
    runtime->archive_handle = runtime->directory_handle = NULL;
}
#else
int wind_hosted_runtime_open(WindHostedRuntime *runtime, const char *sources,
                             const char *cc, int wgc, int memcheck, int threaded) {
    (void)runtime; (void)sources; (void)cc; (void)wgc; (void)memcheck; (void)threaded;
    return 0;
}

void wind_hosted_runtime_close(WindHostedRuntime *runtime) {
    (void)runtime;
}
#endif
