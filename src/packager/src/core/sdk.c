// SPDX-License-Identifier: GPL-3.0-only
#include "internal.h"
#include <stdlib.h>
#include <string.h>
#ifdef __linux__
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

static FILE *open_sdk_file(const char *path) {
    /* Доверенный SDK может поставлять GCC под несколькими именами. */
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat s;
    FILE *stream = !fstat(fd, &s) && S_ISREG(s.st_mode) ? fdopen(fd, "rb") : NULL;
    if (!stream) close(fd);
    return stream;
}

static int installed(const char *key, const char *path) {
    char expected[WPK_PATH];
    if (!strcmp(key, "compiler")) strcpy(expected, "/usr/bin/gcc");
    else if (!strcmp(key, "linker")) strcpy(expected, "/usr/bin/ld");
    else if (!strcmp(key, "assembler")) strcpy(expected, "/usr/bin/as");
    else if (!strcmp(key, "frontend"))
        return (!strncmp(path, "/usr/lib/gcc/", 13) || !strncmp(path, "/usr/libexec/gcc/", 17)) &&
               !strcmp(strrchr(path, '/') + 1, "cc1");
    else if (!strncmp(key, "build_", 6)) snprintf(expected, sizeof expected, "/usr/bin/%s", key + 6);
    else if (!strcmp(key, "headers")) return !strncmp(path, "/usr/include/", 13);
    else if (!strcmp(key, "libc") && strstr(wpk_native_target(), "-musl"))
        strcpy(expected, "/usr/lib/libc.so");
    else if (!strcmp(key, "lib_m") && strstr(wpk_native_target(), "-musl"))
        strcpy(expected, "/usr/lib/libm.a");
    else if (!strcmp(key, "runtime_c") || !strcmp(key, "runtime_m")) {
        return (!strncmp(path, "/usr/lib/", 9) || !strncmp(path, "/lib/", 5)) &&
               !strcmp(strrchr(path, '/') + 1, !strcmp(key, "runtime_c") ? "libc.so.6" : "libm.so.6");
    } else if (!strncmp(key, "lib_", 4) || !strcmp(key, "libc")) {
        const char *name = !strcmp(key, "libc") ? "c" : key + 4;
        snprintf(expected, sizeof expected, "lib%s.so", name);
        const char *base = strrchr(path, '/') + 1;
        return (!strncmp(path, "/usr/lib/", 9) || !strncmp(path, "/lib/", 5)) &&
               !strncmp(base, expected, strlen(expected)) &&
               (!base[strlen(expected)] || base[strlen(expected)] == '.');
    } else return 1;
    struct stat a, b;
    return !stat(path, &a) && !stat(expected, &b) && a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}
#else
#define open_sdk_file wpk_open_read
#endif

static int has(const toml_table_t *files, const char *role, const char *name) {
    char key[WPK_NAME + 16];
    snprintf(key, sizeof key, "%s%s", role, name);
    return toml_key_exists(files, key);
}

WpkStatus wpk_sdk(WpkSelection *plan, int preparing, WpkReader *reader, WpkError *error) {
    const char *profile = getenv("WNDPKG_SDK");
    int native = 0, required = 0;
    for (size_t i = 0; i < plan->count; i++) {
        native |= !!*plan->items[i].ffi.target;
        required |= !!*plan->items[i].ffi.system_version;
    }
    if (!native) return WPK_OK;
    if (!profile || !*profile)
        return *plan->sdk || required ? wpk_error(error, "Pinned SDK requires WNDPKG_SDK") : WPK_OK;
    if (!preparing && !*plan->sdk) return wpk_error(error, "Reinstall this graph with WNDPKG_SDK");
    const char *overrides[] = {"LIBRARY_PATH","COMPILER_PATH","GCC_EXEC_PREFIX","CPATH","C_INCLUDE_PATH",
                               "LD_PRELOAD","LD_LIBRARY_PATH","LD_AUDIT","SDKROOT","DYLD_LIBRARY_PATH","DYLD_INSERT_LIBRARIES"};
    for (size_t i = 0; i < sizeof overrides / sizeof *overrides; ++i)
        if (getenv(overrides[i])) return wpk_error(error, "Pinned SDK forbids %s", overrides[i]);
    toml_table_t *sdk = NULL;
    if (!wpk_absolute(profile) || wpk_read_toml(profile, &sdk, error) != WPK_OK)
        return wpk_error(error, "Cannot read the absolute WNDPKG_SDK profile");
    toml_table_t *files = toml_table_in(sdk, "files");
    toml_table_t *versions = toml_table_in(sdk, "versions");
    char *data = calloc(1, 65536), digest[WPK_SHA256];
    size_t used = 0;
    const char *invalid_file = NULL;
    int valid = data && files && versions && wpk_native_target() && toml_table_ntab(sdk) == 2 &&
        !toml_table_narr(sdk) && !toml_table_nkval(sdk) && !toml_table_narr(files) && !toml_table_ntab(files) &&
        !toml_table_narr(versions) && !toml_table_ntab(versions) &&
        toml_table_nkval(files) == toml_table_nkval(versions) && toml_table_nkval(files) <= 256 &&
        has(files, "", "compiler") && has(files, "", "linker") && has(files, "", "headers") &&
        has(files, "", "libc");
#ifdef __linux__
    valid = valid && has(files, "", "assembler") && has(files, "", "frontend");
    if (valid && strstr(wpk_native_target(), "-gnu"))
        valid = has(files, "", "runtime_c") && (!has(files, "", "lib_m") || has(files, "", "runtime_m"));
#endif
    if (valid) used = strlen(strcpy(data, wpk_native_target()));
    for (size_t i = 0; valid && i < plan->count; i++) {
        WpkPackage *p = plan->items + i;
        if (*p->ffi.system_version) {
            char key[WPK_NAME + 4];
            snprintf(key, sizeof key, "lib_%s", p->ffi.libraries[0]);
            toml_datum_t version = toml_string_in(versions, key);
            valid = version.ok && !strcmp(version.u.s, p->ffi.system_version);
            if (version.ok) free(version.u.s);
        }
        if (*p->build.system && !has(files, "build_", p->build.system)) valid = 0;
        for (size_t j = 0; j < p->ffi.count; j++)
            if (!has(files, "lib_", p->ffi.libraries[j])) valid = 0;
    }
    for (int i = 0; valid && i < toml_table_nkval(files); ++i) {
        const char *key = toml_key_in(files, i);
        toml_datum_t path = toml_string_in(files, key), version = toml_string_in(versions, key);
        char hash[WPK_SHA256];
        FILE *input = NULL;
        valid = wpk_library_name(key) && path.ok && version.ok && wpk_library_name(version.u.s) &&
            wpk_absolute(path.u.s) && strlen(path.u.s) < WPK_PATH && (input = open_sdk_file(path.u.s));
#ifdef __linux__
        if (valid) valid = installed(key, path.u.s);
#endif
        if (valid) valid = wpk_digest(input, NULL, hash);
        if (input) fclose(input);
        if (valid) {
            int n = snprintf(data + used, 65536 - used, "\n%s:%s:%s", key, version.u.s, hash);
            valid = n > 0 && (size_t)n < 65536 - used;
            if (valid) used += (size_t)n;
            if (reader && !strcmp(key, "compiler")) strcpy(reader->compiler, path.u.s);
        }
        if (path.ok) free(path.u.s);
        if (version.ok) free(version.u.s);
        if (!valid) invalid_file = key;
    }
    if (invalid_file) wpk_error(error, "Invalid SDK file for role '%s'", invalid_file);
    valid = valid && wpk_digest(NULL, data, digest) && (preparing || !strcmp(plan->sdk, digest));
    if (valid && preparing) strcpy(plan->sdk, digest);
    free(data);
    toml_free(sdk);
    if (valid) return WPK_OK;
    if (invalid_file) return WPK_ERROR;
    return wpk_error(error, "SDK profile is incomplete or differs from the locked fingerprint");
}
