// SPDX-License-Identifier: GPL-3.0-only
#include "internal.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned char Byte;
static uint32_t u16(const Byte *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t u32(const Byte *p) { return u16(p) | u16(p + 2) << 16; }
static uint64_t u64(const Byte *p) { return u32(p) | (uint64_t)u32(p + 4) << 32; }
static int fits(size_t size, uint64_t offset, uint64_t count) {
    return offset <= size && count <= size - offset;
}

static int macho(const Byte *p, size_t size, const WpkArtifact *a, int shared,
                 WpkSharedNeed need, void *ctx) {
    uint32_t cpu = !strcmp(a->target, "aarch64-apple-darwin") ? 0x100000c : 0x1000007;
    if (size < 32 || u32(p) != 0xfeedfacf || u32(p + 4) != cpu ||
        (u32(p + 8) & 0xffffff) != (cpu == 0x100000c ? 0u : 3u) ||
        u32(p + 12) != (shared ? 6u : 1u) || !fits(size, 32, u32(p + 20))) return 0;
    size_t off = 32, end = off + u32(p + 20);
    int id = 0, deployment = 0, segments = 0, signed_code = 0;
    for (uint32_t i = 0; i < u32(p + 16); i++) {
        if (!fits(end, off, 8)) return 0;
        const Byte *cmd = p + off;
        uint32_t type = u32(cmd), n = u32(cmd + 4);
        if (n < 8 || n % 8 || !fits(end, off, n)) return 0;
        if (type == 0x19) {
            if (n < 72 || !fits(size, u64(cmd + 40), u64(cmd + 48)) ||
                72ull + 80ull * u32(cmd + 64) != n) return 0;
            for (size_t j = 72; j < n; j += 80)
                if (!memcmp(cmd + j + 16, "__LLVM", 6)) return 0;
            segments++;
        } else if (type == 0x32 || type == 0x24) {
            if (++deployment != 1 || (type == 0x32 ? n < 24 || u32(cmd + 8) != 1 : n != 16)) return 0;
            uint32_t minimum = u32(cmd + (type == 0x32 ? 12 : 8));
            if (!minimum || minimum > (15u << 16)) return 0;
        } else if (type == 0x1d) {
            if (++signed_code != 1 || n != 16 || u32(cmd + 12) < 12 ||
                !fits(size, u32(cmd + 8), u32(cmd + 12))) return 0;
        } else if (type == 0xd || type == 0xc) {
            uint32_t at;
            if (!shared || n < 24 || (at = u32(cmd + 8)) < 24 || at >= n || !memchr(cmd + at, 0, n - at)) return 0;
            const char *path = (const char *)cmd + at;
            if (type == 0xd) {
                if (++id != 1 || strncmp(path, "@rpath/", 7) || strcmp(path + 7, a->path + 4)) return 0;
            } else if (strcmp(path, "/usr/lib/libSystem.B.dylib") && strcmp(path, "/usr/lib/libc++.1.dylib")) {
                if (strncmp(path, "@loader_path/", 13) || !wpk_library_name(path + 13) ||
                    !need || !need(path + 13, ctx)) return 0;
            }
        } else if (type == 0x8000001c || type == 0x80000018 || type == 0x8000001f ||
                   type == 0x80000023 || type == 0x20 || type == 0x27 || type == 0xe || type == 0xf ||
                   type == 0x2d || type == 0x25 || type == 0x2f || type == 0x30) return 0;
        off += n;
    }
    return off == end && segments && deployment && id == shared && (!shared || signed_code);
}

static int coff(const Byte *p, size_t size, int import) {
    if (size < 20 || u16(p) != 0x8664 || u16(p + 16) || (u16(p + 18) & 0x2002)) return 0;
    uint32_t count = u16(p + 2);
    if (!count || count > 4096 || !fits(size, 20, count * 40) ||
        !fits(size, u32(p + 8), 18ull * u32(p + 12))) return 0;
    int idata = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const Byte *s = p + 20 + i * 40;
        if (!memcmp(s, ".idata$", 7)) idata = 1;
        if (!memcmp(s, ".drectve", 8) || !memcmp(s, ".llvm", 5) || !memcmp(s, ".gnu.lto", 8) ||
            (u32(s + 20) && !fits(size, u32(s + 20), u32(s + 16))) ||
            !fits(size, u32(s + 24), 10ull * u16(s + 32))) return 0;
    }
    return import == idata;
}

int wpk_desktop_object(FILE *file, long offset, long size, const WpkArtifact *a) {
    if (size < 20 || size > 256L * 1024 * 1024) return 0;
    Byte *bytes = malloc((size_t)size);
    int result = 0;
    if (!bytes || fseek(file, offset, SEEK_SET) || fread(bytes, 1, size, file) != (size_t)size) goto done;
    if (!strcmp(a->target, "x86_64-windows-ucrt"))
        result = coff(bytes, size, wpk_import_library(a->path));
    else if (strstr(a->target, "-apple-darwin"))
        result = macho(bytes, size, a, 0, NULL, NULL);
done:
    free(bytes);
    return result;
}

typedef struct { const Byte *data, *sections; size_t size; uint32_t count; } PE;

static const Byte *rva(const PE *pe, uint32_t addr, size_t length) {
    if (!addr) return NULL;
    for (uint32_t i = 0; i < pe->count; i++) {
        const Byte *s = pe->sections + 40 * i;
        if (addr < u32(s + 12)) continue;
        uint32_t delta = addr - u32(s + 12);
        if (fits(u32(s + 16), delta, length) && fits(pe->size, u32(s + 20), u32(s + 16)))
            return pe->data + u32(s + 20) + delta;
    }
    return NULL;
}

static const char *pe_name(const PE *pe, uint32_t addr) {
    const Byte *p = rva(pe, addr, 1);
    if (!p) return NULL;
    for (size_t n = 1; n <= WPK_NAME && rva(pe, addr, n); n++)
        if (!p[n - 1]) return wpk_library_name((const char *)p) ? (const char *)p : NULL;
    return NULL;
}

static int system_dll(const char *name) {
    const char *known[] = {"kernel32.dll", "ucrtbase.dll", "advapi32.dll", "ws2_32.dll", "user32.dll",
                           "ntdll.dll", "bcrypt.dll", "ole32.dll", "gdi32.dll", "shell32.dll"};
    for (size_t i = 0; i < sizeof known / sizeof *known; i++)
        if (!wpk_case_order(name, known[i])) return 1;
    return !strncmp(name, "api-ms-win-crt-", 15);
}

static int pe_image(const Byte *p, size_t size, const WpkArtifact *a, WpkSharedNeed need, void *ctx) {
    if (size < 64 || memcmp(p, "MZ", 2)) return 0;
    size_t off = u32(p + 60);
    if (!fits(size, off, 264)) return 0;
    const Byte *head = p + off, *opt = head + 24;
    uint32_t count = u16(head + 6);
    if (memcmp(head, "PE\0\0", 4) || u16(head + 4) != 0x8664 || !count || count > 96 ||
        u16(head + 20) != 240 || (u16(head + 22) & 0x2002) != 0x2002 || u16(opt) != 0x20b ||
        u32(opt + 108) != 16 || u32(opt + 216) || u32(opt + 224) || !fits(size, off + 264, 40 * count)) return 0;
    PE pe = {p, opt + 240, size, count};
    const Byte *exports = rva(&pe, u32(opt + 112), 40);
    if (!exports || !u32(exports + 24) || u32(exports + 24) > 65536 ||
        !rva(&pe, u32(exports + 32), 4 * u32(exports + 24))) return 0;
    const char *name = pe_name(&pe, u32(exports + 12));
    if (!name || strcmp(name, a->path + 4) || system_dll(name)) return 0;
    uint32_t bytes = u32(opt + 124);
    const Byte *imports = rva(&pe, u32(opt + 120), bytes);
    if (!imports || bytes < 20 || bytes > 1048576) return 0;
    for (uint32_t i = 0; i <= bytes - 20; i += 20) {
        const Byte *entry = imports + i;
        if (!memcmp(entry, (Byte[20]){0}, 20)) return 1;
        const char *dep = pe_name(&pe, u32(entry + 12));
        if (!dep || !wpk_case_order(dep, "msvcrt.dll") || !wpk_case_order(dep, name)) return 0;
        if (!system_dll(dep) && (!need || !need(dep, ctx))) return 0;
    }
    return 0;
}

int wpk_desktop_image(FILE *file, const WpkArtifact *a, WpkSharedNeed need, void *ctx) {
    long size;
    if (fseek(file, 0, SEEK_END) || (size = ftell(file)) < 32 || size > 256L * 1024 * 1024 ||
        fseek(file, 0, SEEK_SET)) return 0;
    Byte *p = malloc(size);
    int ok = p && fread(p, 1, size, file) == (size_t)size &&
        (!strcmp(a->target, "x86_64-windows-ucrt") ? pe_image(p, size, a, need, ctx) :
         strstr(a->target, "-apple-darwin") && macho(p, size, a, 1, need, ctx));
    free(p);
    return ok && !fseek(file, 0, SEEK_SET);
}
