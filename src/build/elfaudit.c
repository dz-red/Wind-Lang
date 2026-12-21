// SPDX-License-Identifier: GPL-3.0-only

#include "build/elfaudit.h"

#ifdef __linux__
#include <elf.h>
#include <stdlib.h>
#include <string.h>

enum { EH_SIZE = 64, SH_SIZE = 64, SYM_SIZE = 24, RELA_SIZE = 24, MAX_SECTIONS = 32 };
typedef enum { SEC_INVALID, SEC_TEXT, SEC_DATA, SEC_BSS, SEC_RODATA, SEC_STACK,
               SEC_PROPERTY, SEC_SYMS, SEC_STR, SEC_NAMES, SEC_RELA } SectionKind;

typedef struct {
    const char *name;
    uint64_t offset, length, flags, align, entsize;
    uint32_t name_offset, type, link, info;
    SectionKind kind;
} Section;

typedef struct {
    const unsigned char *bytes;
    size_t length;
    Section sections[MAX_SECTIONS];
    unsigned count, syms, strs, names;
    unsigned char *imports, *exports;
    const Program *program;
    const WindTargetSpec *target;
    char *message;
    size_t capacity;
} Audit;

static uint64_t le(const unsigned char *p, unsigned n) {
    uint64_t value = 0;
    for (unsigned i = 0; i < n; i++) value |= (uint64_t)p[i] << (i * 8);
    return value;
}

static int span(uint64_t offset, uint64_t length, uint64_t limit) {
    return offset <= limit && length <= limit - offset;
}

static WindDiagCode reject(const Audit *a, WindDiagCode code, const char *why, const char *name) {
    if (name) snprintf(a->message, a->capacity, "%s `%.120s` (%s)", why, name, a->target->name);
    else snprintf(a->message, a->capacity, "%s (%s)", why, a->target->name);
    return code;
}

static WindDiagCode malformed(const Audit *a) {
    return reject(a, WD_TARGET_PROFILE, "malformed or unsupported ELF metadata", NULL);
}

static const char *string_at(const Audit *a, const Section *table, uint32_t index) {
    if (index >= table->length) return NULL;
    const unsigned char *start = a->bytes + table->offset + index;
    uint64_t available = table->length - index;
    for (uint64_t i = 0; i < available && i < 4096; i++) {
        if (!start[i]) return (const char *)start;
        if (start[i] < ' ' || start[i] > '~') return NULL;
    }
    return NULL;
}

static int property_note(const Audit *a, const Section *s) {
    const unsigned char *p = a->bytes + s->offset;
    if ((s->length != 32 && s->length != 48) || le(p, 4) != 4 ||
        le(p + 4, 4) != s->length - 16 || le(p + 8, 4) != NT_GNU_PROPERTY_TYPE_0 ||
        memcmp(p + 12, "GNU", 4)) return 0;
    unsigned seen = 0;
    for (uint64_t off = 16; off < s->length; off += 16) {
        uint64_t type = le(p + off, 4);
        unsigned which = type == 0xc0010001 ? 1 : type == 0xc0010002 ? 2 : 0;
        if (!which || (seen & which) || le(p + off + 4, 4) != 4 ||
            le(p + off + 8, 8) > 1) return 0;
        seen |= which;
    }
    return 1;
}

static int payload(const Section *s) {
    return s->kind == SEC_TEXT || s->kind == SEC_DATA || s->kind == SEC_BSS || s->kind == SEC_RODATA;
}

static SectionKind classify(const Section *s) {
    static const struct { const char *name; SectionKind kind; unsigned type, flags; } allowed[] = {
        {".text", SEC_TEXT, SHT_PROGBITS, SHF_ALLOC | SHF_EXECINSTR},
        {".data", SEC_DATA, SHT_PROGBITS, SHF_ALLOC | SHF_WRITE},
        {".bss", SEC_BSS, SHT_NOBITS, SHF_ALLOC | SHF_WRITE},
        {".rodata", SEC_RODATA, SHT_PROGBITS, SHF_ALLOC},
        {".note.gnu.property", SEC_PROPERTY, SHT_NOTE, SHF_ALLOC},
        {".symtab", SEC_SYMS, SHT_SYMTAB, 0},
        {".strtab", SEC_STR, SHT_STRTAB, 0},
        {".shstrtab", SEC_NAMES, SHT_STRTAB, 0}
    };
    for (size_t i = 0; i < sizeof allowed / sizeof *allowed; i++)
        if (!strcmp(allowed[i].name, s->name))
            return s->type == allowed[i].type && s->flags == allowed[i].flags ? allowed[i].kind : SEC_INVALID;
    if (!strcmp(s->name, ".note.GNU-stack") && (s->type == SHT_NOTE || s->type == SHT_PROGBITS) && !s->flags)
        return SEC_STACK;
    if (!strncmp(s->name, ".rela.", 6) && s->type == SHT_RELA && s->flags == SHF_INFO_LINK) return SEC_RELA;
    return SEC_INVALID;
}

static WindDiagCode check_sections(Audit *a, uint64_t table) {
    const unsigned char zero[SH_SIZE] = {0};
    if (memcmp(a->bytes + table, zero, SH_SIZE)) return malformed(a);
    for (unsigned i = 1; i < a->count; i++) {
        const unsigned char *p = a->bytes + table + i * SH_SIZE;
        Section *s = &a->sections[i];
        *s = (Section){.name_offset = (uint32_t)le(p, 4), .type = (uint32_t)le(p + 4, 4),
            .flags = le(p + 8, 8), .offset = le(p + 24, 8), .length = le(p + 32, 8),
            .link = (uint32_t)le(p + 40, 4), .info = (uint32_t)le(p + 44, 4),
            .align = le(p + 48, 8), .entsize = le(p + 56, 8)};
        uint64_t bytes = s->type == SHT_NOBITS ? 0 : s->length;
        if (le(p + 16, 8) || !span(s->offset, bytes, a->length) || s->offset < EH_SIZE ||
            (s->align && ((s->align & (s->align - 1)) || (bytes && s->offset % s->align))))
            return malformed(a);
        if (!bytes) continue;
        if (s->offset < table + a->count * SH_SIZE && table < s->offset + bytes) return malformed(a);
        for (unsigned j = 1; j < i; j++) {
            const Section *prev = &a->sections[j];
            if (prev->type != SHT_NOBITS && prev->length && s->offset < prev->offset + prev->length &&
                prev->offset < s->offset + bytes) return malformed(a);
        }
    }
    Section *names = &a->sections[a->names];
    if (names->type != SHT_STRTAB || !names->length || a->bytes[names->offset]) return malformed(a);
    for (unsigned i = 1; i < a->count; i++) {
        Section *s = &a->sections[i];
        s->name = string_at(a, names, s->name_offset);
        if (!s->name || !*s->name) return malformed(a);
        for (unsigned j = 1; j < i; j++)
            if (!strcmp(a->sections[j].name, s->name)) return malformed(a);
        s->kind = classify(s);
        if (s->kind == SEC_INVALID)
            return reject(a, WD_TARGET_OBJECT, "unexpected section", s->name);
        if (s->kind == SEC_SYMS) a->syms = i;
        if (s->kind == SEC_STR) a->strs = i;
        if (s->kind == SEC_SYMS || s->kind == SEC_RELA) continue;
        if (s->info || s->link || s->entsize || (s->kind == SEC_STACK && s->length)) return malformed(a);
        if (s->kind == SEC_PROPERTY && !property_note(a, s))
            return reject(a, WD_TARGET_OBJECT, "unsupported GNU properties in section", s->name);
        if (payload(s) && s->length > a->target->max_static_bytes) return malformed(a);
    }
    return 0;
}

static int declaration(const Audit *a, const char *name, WindFuncLinkage linkage) {
    for (int i = 0; i < a->program->body.n; i++) {
        const Stmt *s = a->program->body.items[i];
        if (s->kind == ST_FUNC && s->as.func.linkage == linkage && !strcmp(s->as.func.name, name)) return i;
    }
    return -1;
}

static int allowed_import(const Audit *a, const char *name) {
    if (!strcmp(name, WIND_FS_ALLOC_SYMBOL)) return a->program->freestanding_services & (WIND_FS_ALLOC | WIND_FS_DEFER_ALLOC);
    if (!strcmp(name, WIND_FS_FREE_SYMBOL)) return a->program->freestanding_services & (WIND_FS_FREE | WIND_FS_DEFER_ALLOC);
    if (a->program->freestanding_memcheck) {
        if (!strcmp(name, "wind_fs_mc_before_alloc") || !strcmp(name, "wind_fs_mc_after_alloc"))
            return a->program->freestanding_services & (WIND_FS_ALLOC | WIND_FS_DEFER_ALLOC);
        if (!strcmp(name, "wind_fs_mc_before_free") || !strcmp(name, "wind_fs_mc_after_free"))
            return a->program->freestanding_services & (WIND_FS_FREE | WIND_FS_DEFER_ALLOC);
    }
    return declaration(a, name, WIND_FUNC_EXTERN) >= 0;
}

static WindDiagCode check_symbols(Audit *a, const Section *sym, size_t count) {
    const Section *strings = &a->sections[a->strs];
    const unsigned char zero[SYM_SIZE] = {0};
    if (memcmp(a->bytes + sym->offset, zero, SYM_SIZE) || !strings->length || a->bytes[strings->offset])
        return malformed(a);
    for (size_t i = 1; i < count; i++) {
        const unsigned char *p = a->bytes + sym->offset + i * SYM_SIZE;
        unsigned bind = ELF64_ST_BIND(p[4]), type = ELF64_ST_TYPE(p[4]);
        unsigned section = (unsigned)le(p + 6, 2);
        uint64_t value = le(p + 8, 8), size = le(p + 16, 8);
        const char *name = string_at(a, strings, (uint32_t)le(p, 4));
        if (!name) return malformed(a);
        if (p[5] != STV_DEFAULT || bind != (i < sym->info ? STB_LOCAL : STB_GLOBAL))
            return reject(a, WD_TARGET_OBJECT, "unsupported binding or visibility for symbol", name);
        if (section == SHN_UNDEF) {
            if (bind != STB_GLOBAL || value || size || (type != STT_NOTYPE && type != STT_FUNC) ||
                !allowed_import(a, name))
                return reject(a, WD_TARGET_OBJECT, "unexpected undefined symbol", name);
            a->imports[i] = 1;
            continue;
        }
        if (bind == STB_LOCAL && type == STT_FILE && section == SHN_ABS && !value && !size && *name) continue;
        if (section >= a->count || !payload(&a->sections[section]) || !span(value, size, a->sections[section].length))
            return reject(a, WD_TARGET_OBJECT, "unsupported definition for symbol", name);
        if (bind == STB_GLOBAL) {
            int expected = declaration(a, name, WIND_FUNC_EXPORT);
            if (expected < 0) return reject(a, WD_TARGET_OBJECT, "unexpected exported symbol", name);
            if (a->exports[expected] || type != STT_FUNC || a->sections[section].kind != SEC_TEXT || !size)
                return reject(a, WD_TARGET_OBJECT, "invalid exported function", name);
            a->exports[expected] = 1;
        } else if ((type != STT_FUNC && type != STT_OBJECT && type != STT_NOTYPE && type != STT_SECTION) ||
                   (type == STT_SECTION && (*name || value || size))) {
            return reject(a, WD_TARGET_OBJECT, "unsupported local symbol", name);
        }
    }
    return 0;
}

static WindDiagCode check_relocations(Audit *a, const Section *sym, size_t count) {
    const Section *strings = &a->sections[a->strs];
    for (unsigned i = 1; i < a->count; i++) {
        const Section *s = &a->sections[i];
        if (s->kind != SEC_RELA) continue;
        if (s->link != a->syms || !s->info || s->info >= a->count || s->entsize != RELA_SIZE ||
            !s->length || s->length % RELA_SIZE) return malformed(a);
        const Section *dest = &a->sections[s->info];
        if (strcmp(s->name + 5, dest->name) || !payload(dest) || dest->kind == SEC_BSS) return malformed(a);
        for (uint64_t offset = 0; offset < s->length; offset += RELA_SIZE) {
            const unsigned char *p = a->bytes + s->offset + offset;
            uint64_t info = le(p + 8, 8), index = info >> 32;
            unsigned type = (uint32_t)info, width = 4;
            switch (type) {
                case R_X86_64_64: width = 8; break;
                case R_X86_64_PC32: case R_X86_64_PLT32: case R_X86_64_32: case R_X86_64_32S: break;
                default: return reject(a, WD_TARGET_OBJECT, "unsupported relocation type in", s->name);
            }
            if (!index || index >= count || !span(le(p, 8), width, dest->length)) return malformed(a);
            const unsigned char *symbol = a->bytes + sym->offset + index * SYM_SIZE;
            if (ELF64_ST_TYPE(symbol[4]) == STT_FILE) return malformed(a);
            if (a->imports[index]) {
                if ((type != R_X86_64_PLT32 && type != R_X86_64_PC32) || dest->kind != SEC_TEXT ||
                    le(p + 16, 8) != UINT64_MAX - 3)
                    return reject(a, WD_TARGET_OBJECT, "unsupported relocation to import",
                                  string_at(a, strings, (uint32_t)le(symbol, 4)));
                a->imports[index] = 2;
            }
        }
    }
    for (size_t i = 1; i < count; i++) {
        if (a->imports[i] != 1) continue;
        const unsigned char *p = a->bytes + sym->offset + i * SYM_SIZE;
        return reject(a, WD_TARGET_OBJECT, "unreferenced undefined symbol",
                      string_at(a, strings, (uint32_t)le(p, 4)));
    }
    return 0;
}

static WindDiagCode check_elf(Audit *a) {
    const unsigned char *b = a->bytes;
    if (a->length < EH_SIZE || memcmp(b, ELFMAG, SELFMAG) || b[EI_CLASS] != a->target->elf_class ||
        b[EI_DATA] != a->target->elf_data || b[EI_VERSION] != EV_CURRENT ||
        (b[EI_OSABI] != ELFOSABI_NONE && b[EI_OSABI] != ELFOSABI_GNU) || b[EI_ABIVERSION] ||
        le(b + 16, 2) != ET_REL || le(b + 18, 2) != a->target->elf_machine || le(b + 20, 4) != EV_CURRENT) {
        snprintf(a->message, a->capacity, "not an ELF64 relocatable object for %s", a->target->name);
        return WD_TARGET_PROFILE;
    }
    uint64_t table = le(b + 40, 8);
    a->count = (unsigned)le(b + 60, 2);
    a->names = (unsigned)le(b + 62, 2);
    if (le(b + 24, 8) || le(b + 32, 8) || le(b + 48, 4) || le(b + 52, 2) != EH_SIZE ||
        le(b + 54, 4) || le(b + 58, 2) != SH_SIZE || a->count > MAX_SECTIONS ||
        !a->names || a->names >= a->count || table < EH_SIZE || !span(table, a->count * SH_SIZE, a->length))
        return malformed(a);
    WindDiagCode error = check_sections(a, table);
    if (error) return error;
    if (!a->syms || !a->strs || a->sections[a->names].kind != SEC_NAMES) return malformed(a);
    const Section *sym = &a->sections[a->syms];
    size_t count = (size_t)(sym->length / SYM_SIZE);
    if (sym->link != a->strs || sym->entsize != SYM_SIZE || sym->length % SYM_SIZE ||
        !sym->info || sym->info > count) return malformed(a);
    a->imports = calloc(count, 1);
    a->exports = calloc((size_t)a->program->body.n + 1, 1);
    if (!a->imports || !a->exports) return reject(a, WD_IO, "cannot allocate ELF audit tables", NULL);
    error = check_symbols(a, sym, count);
    if (error) return error;
    for (int i = 0; i < a->program->body.n; i++) {
        const Stmt *s = a->program->body.items[i];
        if (s->kind == ST_FUNC && s->as.func.linkage == WIND_FUNC_EXPORT && !a->exports[i])
            return reject(a, WD_TARGET_OBJECT, "missing exported function", s->as.func.name);
    }
    error = check_relocations(a, sym, count);
    if (error) return error;
    for (unsigned i = 1; i < a->count; i++) if (a->sections[i].kind == SEC_STACK) return 0;
    return reject(a, WD_TARGET_OBJECT, "missing non-executable stack marker", NULL);
}

WindDiagCode wind_audit_elf(const unsigned char *bytes, size_t length, const Program *program,
                           const WindTargetSpec *target, char *message, size_t capacity) {
    Audit a = {.bytes = bytes, .length = length, .program = program, .target = target,
               .message = message, .capacity = capacity};
    WindDiagCode result = check_elf(&a);
    free(a.imports);
    free(a.exports);
    return result;
}
#endif
