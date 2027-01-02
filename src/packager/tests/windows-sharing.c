// SPDX-License-Identifier: GPL-3.0-only

#include "internal.h"
#include <windows.h>
#undef NDEBUG
#include <assert.h>

static HANDLE open_writer(void) {
    return CreateFileW(L".", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
}

static DWORD WINAPI release_writer(void *writer) {
    Sleep(50);
    return CloseHandle(writer) ? 0 : 1;
}

int main(void) {
    WpkDir dir;
    WpkError error = {0};
    HANDLE writer = open_writer();
    assert(writer != INVALID_HANDLE_VALUE);
    assert(wpk_dir_open(".", &dir, &error) == WPK_ERROR);

    HANDLE thread = CreateThread(NULL, 0, release_writer, writer, 0, NULL);
    assert(thread);
    assert(wpk_dir_open(".", &dir, &error) == WPK_OK);
    assert(WaitForSingleObject(thread, 5000) == WAIT_OBJECT_0);
    CloseHandle(thread);

    /* После ожидания каталог всё ещё защищён от записи. */
    assert(open_writer() == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION);
    wpk_dir_close(&dir);
    writer = open_writer();
    assert(writer != INVALID_HANDLE_VALUE);
    CloseHandle(writer);
    return 0;
}
