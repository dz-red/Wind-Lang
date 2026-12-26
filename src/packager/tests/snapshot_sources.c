// SPDX-License-Identifier: GPL-3.0-only
#include "internal.h"
#include <assert.h>
#include <string.h>

int main(int argc, char **argv) {
    assert(argc == 2);
    WpkError error;
    WpkDir dir;
    assert(wpk_dir_open(argv[1], &dir, &error) == WPK_OK);
    const char original[] = "func.value() -> int { return 1 }\n";
    const char replacement[] = "func.value() -> int { return 2 }\n";
    FILE *file = wpk_dir_write(&dir, "main.wnd");
    assert(file && fwrite(original, 1, sizeof original - 1, file) == sizeof original - 1 && !fclose(file));
    char digest[WPK_SHA256];
    assert(wpk_copy_snapshot(&dir, NULL, digest, &error) == WPK_OK);
    wpk_dir_close(&dir);

    WpkSourceIndex *index;
    assert(wpk_snapshot_sources(argv[1], digest, &index, &error) == WPK_OK);
    assert(wpk_verify_snapshot(argv[1], digest, &error) == WPK_OK);
    size_t size;
    assert(wpk_snapshot_source_size(index, "main.wnd", &size) && size == sizeof original - 1);
    assert(wpk_snapshot_source_matches(index, "main.wnd", original, size));
    assert(!wpk_snapshot_source_matches(index, "main.wnd", replacement, size));
    assert(!wpk_snapshot_source_matches(index, "main.wnd", original, size - 1));
    assert(!wpk_snapshot_source_matches(index, "main.wnd", original, size + 1));
    assert(!wpk_snapshot_source_size(index, "Main.wnd", &size));
    wpk_snapshot_sources_free(index);

    digest[0] = digest[0] == '0' ? '1' : '0';
    assert(wpk_snapshot_sources(argv[1], digest, &index, &error) == WPK_ERROR && !index);
    puts("Verified source index only accepts the bytes and spelling from the selected snapshot");
}
