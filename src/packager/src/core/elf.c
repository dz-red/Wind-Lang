// SPDX-License-Identifier: GPL-3.0-only
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "internal.h"
#include <stdlib.h>
#include <string.h>

#if defined(__linux__)
#include <elf.h>
#include <stdint.h>
#ifdef __GLIBC__
#include <gnu/libc-version.h>
#endif

typedef struct {
    FILE *file;
    uint64_t size;
    Elf64_Phdr ph[128];
    size_t count;
    char *strings;
    size_t length;
} Image;

static int read_at(Image *img, uint64_t offset, void *out, size_t size) {
    return offset <= img->size && size <= img->size - offset &&
           !fseek(img->file, (long)offset, SEEK_SET) && fread(out, 1, size, img->file) == size;
}

/* Загрузчик использует адреса из PT_LOAD, а не имена секций. */
static int read_virtual(Image *img, uint64_t addr, void *out, size_t size) {
    for (size_t i = 0; i < img->count; ++i) {
        const Elf64_Phdr *p = &img->ph[i];
        if (p->p_type != PT_LOAD || addr < p->p_vaddr) continue;
        uint64_t delta = addr - p->p_vaddr;
        if (delta <= p->p_filesz && size <= p->p_filesz - delta)
            return read_at(img, p->p_offset + delta, out, size);
    }
    return 0;
}

static const char *lookup(Image *img, uint64_t at) {
    if (at >= img->length) return NULL;
    const char *s = img->strings + at;
    size_t left = img->length - at;
    return *s && memchr(s, 0, left < WPK_NAME ? left : WPK_NAME) ? s : NULL;
}

static int system_dependency(const char *name) {
#ifdef __GLIBC__
    return !strcmp(name, "libc.so.6") || !strcmp(name, "libm.so.6") ||
           !strcmp(name, "libpthread.so.0") || !strcmp(name, "libdl.so.2") ||
           !strcmp(name, "librt.so.1");
#elif defined(__aarch64__)
    return !strcmp(name, "libc.musl-aarch64.so.1");
#else
    return !strcmp(name, "libc.musl-x86_64.so.1");
#endif
}

static int versions(Image *img, uint64_t addr, uint64_t count) {
    if (!addr || !count) return !addr && !count;
    if (count > 64) return 0;
    for (size_t i = 0; i < count; i++) {
        Elf64_Verneed v;
        if (!read_virtual(img, addr, &v, sizeof v) || v.vn_version != 1 ||
            !v.vn_cnt || v.vn_cnt > 256 || v.vn_aux > UINT64_MAX - addr) return 0;
        const char *name = lookup(img, v.vn_file);
        if (!name || !system_dependency(name)) return 0;
        uint64_t aux = addr + v.vn_aux;
        for (size_t j = 0; j < v.vn_cnt; j++) {
            Elf64_Vernaux a;
            if (!read_virtual(img, aux, &a, sizeof a)) return 0;
            const char *version = lookup(img, a.vna_name);
#ifdef __GLIBC__
            if (!version || strncmp(version, "GLIBC_", 6) || !version[6] ||
                version[6 + strspn(version + 6, "0123456789.")] ||
                strverscmp(version + 6, gnu_get_libc_version()) > 0) return 0;
#else
            (void)version;
            return 0;
#endif
            if (a.vna_next > UINT64_MAX - aux || !!a.vna_next != (j + 1 < v.vn_cnt)) return 0;
            aux += a.vna_next;
        }
        if (v.vn_next > UINT64_MAX - addr || !!v.vn_next != (i + 1 < count)) return 0;
        addr += v.vn_next;
    }
    return 1;
}

static int inspect(Image *img, const WpkArtifact *artifact, WpkSharedNeed dependency, void *context) {
    Elf64_Ehdr h;
    if (!read_at(img, 0, &h, sizeof h) || memcmp(h.e_ident, "\177ELF\002\001\001", 7) ||
        (h.e_ident[EI_OSABI] != 0 && h.e_ident[EI_OSABI] != 3) ||
        h.e_type != ET_DYN || h.e_version != EV_CURRENT || h.e_ehsize != sizeof h ||
        h.e_machine != (!strncmp(artifact->target, "x86_64-", 7) ? EM_X86_64 : EM_AARCH64) ||
        h.e_phentsize != sizeof(Elf64_Phdr) || !h.e_phnum || h.e_phnum > 128 ||
        !read_at(img, h.e_phoff, img->ph, h.e_phnum * sizeof(Elf64_Phdr))) return 0;
    img->count = h.e_phnum;
    Elf64_Phdr *dyn = NULL;
    for (size_t i = 0; i < img->count; i++) {
        Elf64_Phdr *p = &img->ph[i];
        if (p->p_offset > img->size || p->p_filesz > img->size - p->p_offset ||
            p->p_type == PT_INTERP || (p->p_type == PT_GNU_STACK && (p->p_flags & PF_X))) return 0;
        if (p->p_type == PT_LOAD) {
            if (p->p_filesz > p->p_memsz || p->p_memsz > UINT64_MAX - p->p_vaddr ||
                (p->p_flags & (PF_W | PF_X)) == (PF_W | PF_X)) return 0;
            for (size_t j = 0; j < i; j++)
                if (img->ph[j].p_type == PT_LOAD &&
                    img->ph[j].p_vaddr + img->ph[j].p_memsz > p->p_vaddr) return 0;
        }
        if (p->p_type == PT_DYNAMIC) {
            if (dyn) return 0;
            dyn = p;
        }
    }
    Elf64_Dyn entries[512];
    if (!dyn || !dyn->p_filesz || dyn->p_filesz > sizeof entries || dyn->p_filesz % sizeof *entries ||
        !read_virtual(img, dyn->p_vaddr, entries, dyn->p_filesz)) return 0;
    uint64_t table = 0, soname = 0, runpath = 0, need = 0, nneed = 0;
    size_t n = 0;
    for (; n < dyn->p_filesz / sizeof *entries; ++n) {
        Elf64_Dyn d = entries[n];
        if (d.d_tag == DT_NULL) break;
        uint64_t value = d.d_un.d_val;
        switch (d.d_tag) {
        case DT_STRTAB: if (table || !value) return 0; table = value; break;
        case DT_STRSZ: if (img->length || !value || value > 16*1024*1024) return 0; img->length = value; break;
        case DT_SONAME: if (soname || !value) return 0; soname = value; break;
        case DT_RUNPATH: if (runpath || !value) return 0; runpath = value; break;
        case DT_VERNEED: if (need || !value) return 0; need = value; break;
        case DT_VERNEEDNUM: if (nneed || !value) return 0; nneed = value; break;
        case DT_FLAGS: if (value & DF_TEXTREL) return 0; break;
        case DT_FLAGS_1: if (value & 0x08000000) return 0; break;
        case DT_RPATH: case DT_TEXTREL: case DT_FILTER: case DT_AUXILIARY:
        case DT_AUDIT: case DT_DEPAUDIT: return 0;
        }
    }
    if (n == dyn->p_filesz / sizeof *entries || !table || !img->length ||
        !(img->strings = malloc(img->length)) || !read_virtual(img, table, img->strings, img->length)) return 0;
    const char *name = lookup(img, soname), *path = lookup(img, runpath);
    if (!soname || !name || strcmp(name, artifact->path + 4) || system_dependency(name) ||
        (runpath && (!path || strcmp(path, "$ORIGIN")))) return 0;
    for (size_t i = 0; i < n; ++i) {
        if (entries[i].d_tag != DT_NEEDED) continue;
        const char *dep = lookup(img, entries[i].d_un.d_val);
        if (!dep || !strcmp(dep, name)) return 0;
        if (system_dependency(dep)) continue;
        if (!runpath || strncmp(dep, "lib", 3) || !wpk_shared(dep) || !wpk_library_name(dep) ||
            !dependency || !dependency(dep, context)) return 0;
    }
    return versions(img, need, nneed);
}
#endif

int wpk_check_shared(FILE *file, const WpkArtifact *artifact, WpkSharedNeed need, void *context) {
    if (!strstr(artifact->target, "-linux-")) return wpk_desktop_image(file, artifact, need, context);
#if defined(__linux__)
    long size;
    if (fseek(file, 0, SEEK_END) || (size = ftell(file)) < 0 || size > 256L*1024*1024) return 0;
    Image img = {.file = file, .size = (uint64_t)size};
    int ok = inspect(&img, artifact, need, context);
    free(img.strings);
    return ok && !fseek(file, 0, SEEK_SET);
#else
    (void)file; (void)artifact; (void)need; (void)context;
    return 0;
#endif
}
