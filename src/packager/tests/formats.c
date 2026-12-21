// SPDX-License-Identifier: GPL-3.0-only
#include "internal.h"
#include <string.h>

int main(int argc, char **argv) {
    if (argc != 3 || strlen(argv[1]) >= WPK_TARGET || strlen(argv[2]) >= WPK_ARTIFACT_PATH) return 2;
    WpkArtifact a = {0};
    strcpy(a.target, argv[1]);
    strcpy(a.path, argv[2]);
    memset(a.digest, 'a', 64);
    FILE *f;
    WpkError error = {0};
    char path[WPK_PATH];
    if (wpk_artifact_open(".", &a, path, &f, &error) != WPK_OK) return 1;
    int ok = !wpk_shared(a.path) || wpk_check_shared(f, &a, NULL, NULL);
    fclose(f);
    return !ok;
}
