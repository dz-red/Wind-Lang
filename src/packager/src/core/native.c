// SPDX-License-Identifier: GPL-3.0-only
#include "internal.h"
#include <string.h>

static unsigned elf_machine(const char *target) {
    if (!strcmp(target, "x86_64-linux-gnu") || !strcmp(target, "x86_64-linux-musl")) return 62;
    if (!strcmp(target, "aarch64-linux-gnu") || !strcmp(target, "aarch64-linux-musl")) return 183;
    return 0;
}

const char *wpk_native_target(void) {
#if defined(__linux__) && defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#if defined(__x86_64__) && defined(__LP64__)
#define WPK_ARCH "x86_64"
#elif defined(__aarch64__) && defined(__LP64__)
#define WPK_ARCH "aarch64"
#endif
#if defined(WPK_ARCH) && defined(__GLIBC__)
    return WPK_ARCH "-linux-gnu";
#elif defined(WPK_ARCH) && defined(WPK_TARGET_MUSL)
    return WPK_ARCH "-linux-musl";
#endif
#endif
    return NULL;
}

const WpkArtifact *wpk_native_artifact(const WpkPackage *package) {
    const char *target = wpk_native_target();
    if (!target) return NULL;
    for (size_t i = 0; i < package->nartifacts; ++i)
        if (!strcmp(package->artifacts[i].target, target)) return &package->artifacts[i];
    return NULL;
}

int wpk_artifact_compare(const void *left, const void *right) {
    return strcmp(((const WpkArtifact *)left)->target, ((const WpkArtifact *)right)->target);
}

static int archive_path(const char *path) {
    size_t length = strlen(path);
    if (length <= 2 || strcmp(path + length - 2, ".a")) return 0;
    while (*path) {
        char member[256];
        size_t n = strcspn(path, "/");
        if (!n || n >= sizeof member) return 0;
        memcpy(member, path, n);
        member[n] = '\0';
        if (!wpk_component(member)) return 0;
        path += n;
        if (*path) ++path;
    }
    return 1;
}

int wpk_artifact_valid(const WpkArtifact *artifact) {
    return elf_machine(artifact->target) && wpk_digest_valid(artifact->digest) &&
           !strncmp(artifact->path, "lib/", 4) && archive_path(artifact->path);
}

int wpk_build_valid(const WpkSourceBuild *build) {
    return (!strcmp(build->system, "make") || !strcmp(build->system, "cmake") ||
            !strcmp(build->system, "meson")) && archive_path(build->output);
}

static int ar_size(const unsigned char field[10], long *size) {
    long value = 0;
    size_t i = 0;
    for (; i < 10 && field[i] >= '0' && field[i] <= '9'; ++i) {
        if (value > (256L * 1024 * 1024 - (field[i] - '0')) / 10) return 0;
        value = value * 10 + field[i] - '0';
    }
    if (!i) return 0;
    for (; i < 10; ++i) if (field[i] != ' ') return 0;
    *size = value;
    return 1;
}

static int archive_format(FILE *file, unsigned machine) {
    unsigned char magic[8];
    if (fseek(file, 0, SEEK_END) != 0) return 0;
    long size = ftell(file);
    if (size < 8 || size > 256L * 1024 * 1024 || fseek(file, 0, SEEK_SET) != 0 ||
        fread(magic, 1, sizeof magic, file) != sizeof magic || memcmp(magic, "!<arch>\n", 8)) return 0;
    int objects = 0;
    for (long offset = 8; offset < size;) {
        unsigned char header[60], elf[64];
        long bytes;
        if (size - offset < (long)sizeof header || fread(header, 1, sizeof header, file) != sizeof header ||
            memcmp(header + 58, "`\n", 2) || !ar_size(header + 48, &bytes)) return 0;
        offset += sizeof header;
        long padded = bytes + (bytes % 2);
        if (padded > size - offset) return 0;
        if (memcmp(header, "/ ", 2) && memcmp(header, "// ", 3) && memcmp(header, "/SYM64/ ", 8)) {
            if (bytes < (long)sizeof elf || fread(elf, 1, sizeof elf, file) != sizeof elf ||
                memcmp(elf, "\177ELF\002\001\001", 7) || elf[16] != 1 || elf[17] != 0 ||
                elf[18] != machine || elf[19] != 0) return 0;
            objects = 1;
        }
        offset += padded;
        if (fseek(file, offset, SEEK_SET) != 0) return 0;
    }
    return objects && fseek(file, 0, SEEK_SET) == 0;
}

WpkStatus wpk_artifact_open(const char *root, const WpkArtifact *artifact, char path[WPK_PATH], FILE **stream, WpkError *error) {
    *stream = NULL;
    if (!wpk_artifact_valid(artifact)) return wpk_error(error, "Invalid native artifact metadata");
    WpkStatus status = wpk_artifact_member_open(root, artifact->path, path, stream, error);
    if (status != WPK_OK) return status;
    if (archive_format(*stream, elf_machine(artifact->target))) return WPK_OK;
    fclose(*stream);
    *stream = NULL;
    return wpk_error(error, "Invalid static archive or incompatible object format: %s", artifact->path);
}
