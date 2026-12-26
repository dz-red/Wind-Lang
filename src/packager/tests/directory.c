// SPDX-License-Identifier: GPL-3.0-only
#ifndef _WIN32
#define _XOPEN_SOURCE 700
#include <unistd.h>
#endif
#include "internal.h"
#include <assert.h>
#include <string.h>

int main(int argc, char **argv) {
    assert(argc == 2);
    WpkDir parent, source, outside, rejected;
    WpkError error;
    assert(wpk_dir_open(argv[1], &parent, &error) == WPK_OK);
    assert(wpk_dir_create(&parent, "source", &source));
    assert(wpk_dir_create(&parent, "outside", &outside));
    assert(!wpk_dir_create(&parent, "CONIN$", &rejected));
    assert(!wpk_dir_write(&source, "CONOUT$.txt"));
    FILE *file = wpk_dir_write(&source, "entry.wnd");
    assert(file && fputs("inside", file) >= 0 && !fclose(file));
    file = wpk_dir_write(&outside, "entry.wnd");
    assert(file && fputs("outside", file) >= 0 && !fclose(file));
    char source_path[WPK_PATH], moved[WPK_PATH], outside_path[WPK_PATH];
    assert(wpk_join(source_path, argv[1], "source"));
    assert(wpk_join(moved, argv[1], "moved"));
    assert(wpk_join(outside_path, argv[1], "outside"));
#ifdef _WIN32
    assert(!wpk_publish(source_path, moved, 0));
#else
    assert(wpk_publish(source_path, moved, 0));
    assert(!symlink(outside_path, source_path));
#endif
    WpkDir child;
    assert(wpk_dir_entry(&source, "entry.wnd", &child, &file) == WPK_FILE);
    char buffer[16];
    assert(fgets(buffer, sizeof buffer, file) && !strcmp(buffer, "inside") && !fclose(file));
#ifndef _WIN32
    assert(wpk_dir_entry(&parent, "source", &child, &file) == WPK_UNSAFE);
    assert(!unlink(source_path));
#endif
    wpk_dir_close(&source);
    wpk_dir_close(&outside);
    WpkDir idle;
    assert(wpk_dir_create(&parent, "idle", &idle));
    wpk_dir_close(&idle);
    char idle_path[WPK_PATH];
    assert(wpk_join(idle_path, argv[1], "idle"));
    assert(!wpk_publish(outside_path, idle_path, 0));
    assert(wpk_kind(outside_path) == WPK_DIR && wpk_kind(idle_path) == WPK_DIR);
    wpk_dir_close(&parent);
    return 0;
}
