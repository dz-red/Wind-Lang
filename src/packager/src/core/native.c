// SPDX-License-Identifier: GPL-3.0-only
#include "internal.h"
#include <stdlib.h>
#include <string.h>

static unsigned elf_machine(const char *target) {
    if (!strcmp(target, "x86_64-linux-gnu") || !strcmp(target, "x86_64-linux-musl")) return 62;
    if (!strcmp(target, "aarch64-linux-gnu") || !strcmp(target, "aarch64-linux-musl")) return 183;
    return 0;
}

const char *wpk_target_abi(const char *target) {
    if (!strcmp(target, "x86_64-windows-ucrt")) return "c-llp64-le-v1";
    if (elf_machine(target) || !strcmp(target, "x86_64-apple-darwin") ||
        !strcmp(target, "aarch64-apple-darwin")) return "c-lp64-le-v1";
    return NULL;
}

const char *wpk_native_target(void) {
#if defined(_WIN64) && defined(__x86_64__) && defined(__MINGW32__) && defined(_UCRT)
    return "x86_64-windows-ucrt";
#elif defined(__APPLE__) && defined(__x86_64__)
    return "x86_64-apple-darwin";
#elif defined(__APPLE__) && defined(__aarch64__)
    return "aarch64-apple-darwin";
#endif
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

static int ends(const char *path, const char *suffix) {
    size_t n = strlen(path), len = strlen(suffix);
    return n > len && !strcmp(path + n - len, suffix);
}

int wpk_shared(const char *path) {
    return ends(path, ".so") || ends(path, ".dylib") || ends(path, ".dll");
}

int wpk_import_library(const char *path) { return ends(path, ".dll.a"); }

int wpk_artifact_set(const WpkPackage *p) {
    for (size_t i = 0; i < p->nartifacts; i++) {
        const char *path = p->artifacts[i].path;
        if (wpk_import_library(path) || ends(path, ".dll")) {
            int paired = 0;
            for (size_t j = 0; j < p->nartifacts; j++) {
                const char *other = p->artifacts[j].path;
                const char *dll = wpk_import_library(path) ? other : path;
                const char *imp = wpk_import_library(path) ? path : other;
                if (ends(dll, ".dll") && wpk_import_library(imp) &&
                    strlen(imp) == strlen(dll) + 2 && !strncmp(imp, dll, strlen(dll))) paired++;
            }
            if (paired != 1) return 0;
        }
        for (size_t j = 0; j < i; j++) if (!wpk_case_order(path, p->artifacts[j].path)) return 0;
    }
    return 1;
}

static int library_path(const char *path) {
    if (wpk_shared(path)) {
        const char *name = strrchr(path, '/');
        name = name ? name + 1 : path;
        if (strncmp(name, "lib", 3) || strlen(name) <= 6 || !wpk_library_name(name) ||
            !wpk_component(name) || (name != path && name != path + 4)) return 0;
        return 1;
    }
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
    int win = !strcmp(artifact->target, "x86_64-windows-ucrt");
    int mac = !strcmp(artifact->target, "x86_64-apple-darwin") || !strcmp(artifact->target, "aarch64-apple-darwin");
    const char *path = artifact->path;
    if (wpk_shared(path) && !ends(path, win ? ".dll" : mac ? ".dylib" : ".so")) return 0;
    if (wpk_import_library(path) && (!win || strchr(path + 4, '/'))) return 0;
    return (win || mac || elf_machine(artifact->target)) && wpk_digest_valid(artifact->digest) &&
           !strncmp(artifact->path, "lib/", 4) && library_path(artifact->path);
}

int wpk_build_valid(const WpkSourceBuild *build) {
    const char *target = *build->target ? build->target : wpk_native_target();
    if (wpk_shared(build->output) && (!target || !ends(build->output,
        strstr(target, "-windows-") ? ".dll" : strstr(target, "-apple-") ? ".dylib" : ".so"))) return 0;
    if (wpk_import_library(build->output)) return 0;
    return (!strcmp(build->system, "make") || !strcmp(build->system, "cmake") ||
            !strcmp(build->system, "meson")) && library_path(build->output) &&
            (!wpk_shared(build->output) || !strchr(build->output, '/'));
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

static unsigned long long little(const unsigned char *p, size_t n) {
    unsigned long long v = 0;
    while (n) v = (v << 8) | p[--n];
    return v;
}

static int relocatable(FILE *file, long start, long bytes, unsigned machine) {
    unsigned char elf[64], section[64];
    if (bytes < 64 || fread(elf, 1, 64, file) != 64 || memcmp(elf, "\177ELF\002\001\001", 7) ||
        (elf[7] != 0 && elf[7] != 3) || little(elf + 16, 2) != 1 ||
        little(elf + 18, 2) != machine || little(elf + 20, 4) != 1 ||
        little(elf + 52, 2) != 64 || little(elf + 56, 2) || little(elf + 58, 2) != 64) return 0;
    unsigned long long table = little(elf + 40, 8), size = (unsigned long long)bytes;
    unsigned count = little(elf + 60, 2), names = little(elf + 62, 2);
    if (!names || names >= count || table < 64 || table > size || count * 64 > size - table ||
        fseek(file, start + (long)table + names * 64, SEEK_SET) || fread(section, 1, 64, file) != 64 ||
        little(section + 4, 4) != 3) return 0;
    unsigned long long strings = little(section + 24, 8), length = little(section + 32, 8);
    if (strings > size || length > size - strings || !length || length > 4194304) return 0;
    char *text = malloc((size_t)length);
    int ok = text && !fseek(file, start + (long)strings, SEEK_SET) &&
             fread(text, 1, length, file) == length && !text[length - 1] &&
             !fseek(file, start + (long)table, SEEK_SET);
    for (unsigned i = 0; ok && i < count; ++i) {
        if (fread(section, 1, 64, file) != 64) { ok = 0; break; }
        unsigned long long name = little(section, 4), off = little(section + 24, 8);
        ok = name < length && strncmp(text + name, ".gnu.lto_", 9) &&
             strncmp(text + name, ".llvm.lto", 9) && strcmp(text + name, ".llvmbc") &&
             (little(section + 4, 4) == 8 || (off <= size && little(section + 32, 8) <= size - off));
    }
    free(text);
    return ok;
}

static int archive_format(FILE *file, const WpkArtifact *artifact) {
    unsigned machine = elf_machine(artifact->target);
    unsigned char magic[8];
    if (fseek(file, 0, SEEK_END) != 0) return 0;
    long size = ftell(file);
    if (size < 8 || size > 256L * 1024 * 1024 || fseek(file, 0, SEEK_SET) != 0 ||
        fread(magic, 1, sizeof magic, file) != sizeof magic || memcmp(magic, "!<arch>\n", 8)) return 0;
    int objects = 0;
    for (long offset = 8; offset < size;) {
        unsigned char header[60];
        long bytes;
        if (size - offset < (long)sizeof header || fread(header, 1, sizeof header, file) != sizeof header ||
            memcmp(header + 58, "`\n", 2) || !ar_size(header + 48, &bytes)) return 0;
        offset += sizeof header;
        long padded = bytes + (bytes % 2);
        if (padded > size - offset) return 0;
        if (memcmp(header, "/ ", 2) && memcmp(header, "// ", 3) && memcmp(header, "/SYM64/ ", 8)) {
            long start = offset;
            if (!memcmp(header, "#1/", 3)) {
                if (!strstr(artifact->target, "-apple-darwin")) return 0;
                long len = 0;
                for (int i = 3; i < 16 && header[i] != ' '; i++) {
                    if (header[i] < '0' || header[i] > '9' || len > 255) return 0;
                    len = len * 10 + header[i] - '0';
                }
                char name[256] = {0};
                if (len <= 0 || len > 255 || len > bytes || fread(name, 1, len, file) != (size_t)len) return 0;
                if (!strcmp(name, "__.SYMDEF") || !strcmp(name, "__.SYMDEF SORTED")) {
                    offset += padded;
                    if (fseek(file, offset, SEEK_SET)) return 0;
                    continue;
                }
                start += len;
                bytes -= len;
            }
            int result = machine ? relocatable(file, offset, bytes, machine) :
                wpk_desktop_object(file, start, bytes, artifact);
            if (!result) return 0;
            if (result == 1) objects = 1;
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
    if (wpk_shared(artifact->path) || archive_format(*stream, artifact)) return WPK_OK;
    fclose(*stream);
    *stream = NULL;
    return wpk_error(error, "Invalid static archive or incompatible object format: %s", artifact->path);
}
