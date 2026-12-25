// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.
#include "wind_fs_memcheck_internal.h"

#if !defined(__x86_64__) || !defined(__ELF__)
#error Freestanding Memcheck requires the x86_64-elf profile
#endif

typedef struct {
    uintptr_t address;
    size_t size, align;
    const WindFsMcSite *site;
    uint64_t id;
    unsigned flags, reserved;
} Entry;

static struct {
    unsigned char *table;
    size_t capacity;
    wind_fs_mc_write_v1 write;
    wind_fs_mc_event_fn_v1 event;
    void *user;
    uint64_t allocated, failed, released, id, dropped;
    uint64_t live, bytes, peak_live, peak_bytes;
    int initialized, callback, preinit, table_full, saturated;
    int live_saturated, bytes_saturated;
} mc;

static int aligned(uintptr_t p, size_t align) { return p % align == 0; }
static int overlaps(uintptr_t a, size_t an, uintptr_t b, size_t bn) {
    return a <= b ? b - a < an : a - b < bn;
}

int wind_fs_mc_requirements_v1(size_t capacity, struct wind_fs_mc_workspace_v1 *out) {
    if (mc.callback) return WIND_FS_MC_E_REENTRANT;
    if (!out || !aligned((uintptr_t)out, _Alignof(struct wind_fs_mc_workspace_v1))) return WIND_FS_MC_E_INVALID;
    if (capacity > SIZE_MAX / sizeof(Entry)) return WIND_FS_MC_E_RANGE;
    out->size = capacity * sizeof(Entry);
    out->alignment = capacity ? _Alignof(Entry) : 1;
    return WIND_FS_MC_OK;
}

int wind_fs_mc_init_v1(const struct wind_fs_mc_config_v1 *c) {
    if (mc.callback) return WIND_FS_MC_E_REENTRANT;
    if (mc.initialized) return WIND_FS_MC_E_ALREADY_INITIALIZED;
    if (!c || !aligned((uintptr_t)c, _Alignof(struct wind_fs_mc_config_v1))) return WIND_FS_MC_E_INVALID;
    if (c->abi_version != WIND_FS_MC_ABI_V1 || c->struct_size < sizeof *c) return WIND_FS_MC_E_ABI;
    struct wind_fs_mc_workspace_v1 requirement;
    int rc = wind_fs_mc_requirements_v1(c->capacity, &requirement);
    if (rc) return rc;
    uintptr_t workspace = (uintptr_t)c->workspace;
    if ((!workspace && (requirement.size || c->workspace_size)) || c->workspace_size < requirement.size ||
        !aligned(workspace, requirement.alignment) || c->workspace_size > UINTPTR_MAX - workspace ||
        (c->workspace_size && overlaps(workspace, c->workspace_size, (uintptr_t)c, sizeof *c)))
        return WIND_FS_MC_E_WORKSPACE;
    mc.table = c->workspace;
    mc.capacity = c->capacity;
    mc.write = c->write;
    mc.event = c->on_event;
    mc.user = c->user;
    volatile unsigned char *bytes = mc.table;
    for (size_t i = 0; i < requirement.size; ++i) bytes[i] = 0;
    mc.initialized = 1;
    return WIND_FS_MC_OK;
}

/* Область может быть массивом байтов, а не массивом Entry. */
static uintptr_t address_at(size_t i) {
    uintptr_t address;
    unsigned char *d = (unsigned char *)&address;
    const unsigned char *s = mc.table + i * sizeof(Entry);
    for (size_t j = 0; j < sizeof address; ++j) d[j] = s[j];
    return address;
}

static void load(size_t i, Entry *entry) {
    volatile unsigned char *d = (unsigned char *)entry;
    const unsigned char *s = mc.table + i * sizeof *entry;
    for (size_t j = 0; j < sizeof *entry; ++j) d[j] = s[j];
}

static void store(size_t i, const Entry *entry) {
    volatile unsigned char *d = mc.table + i * sizeof *entry;
    const unsigned char *s = (const unsigned char *)entry;
    for (size_t j = 0; j < sizeof *entry; ++j) d[j] = s[j];
}

static void erase(size_t i) {
    volatile unsigned char *d = mc.table + i * sizeof(Entry);
    for (size_t j = 0; j < sizeof(uintptr_t); ++j) d[j] = 0;
}

static size_t lookup(uintptr_t address, size_t *available) {
    if (available) *available = mc.capacity;
    for (size_t i = 0; i < mc.capacity; ++i) {
        uintptr_t key = address_at(i);
        if (key == address) return i;
        if (!key && available && *available == mc.capacity) *available = i;
    }
    return mc.capacity;
}

static int complete(void) { return mc.capacity && !mc.table_full && !mc.preinit; }

static void emit(unsigned kind, unsigned severity, const Entry *value, const WindFsMcSite *site, unsigned flags) {
    if (!mc.event) return;
    struct wind_fs_mc_event_v1 e = {
        WIND_FS_MC_ABI_V1, sizeof e, kind, severity,
        flags | (!complete() ? WIND_FS_MC_EVENT_INCOMPLETE : 0) | (mc.saturated ? WIND_FS_MC_EVENT_SATURATED : 0),
        site ? site->line : 0, site ? site->column : 0, 0, (uintptr_t)site,
        value ? value->id : 0, value ? value->address : 0, value ? value->size : 0, value ? value->align : 0,
        site ? site->file : NULL, site ? site->function : NULL
    };
    mc.callback = 1;
    mc.event(mc.user, &e);
    mc.callback = 0;
}

static int add(uint64_t *value, uint64_t amount) {
    int overflow = amount > UINT64_MAX - *value;
    if (overflow) { *value = UINT64_MAX; mc.saturated = 1; }
    else *value += amount;
    return overflow;
}

static void saturation(int previous, const WindFsMcSite *site) {
    if (!previous && mc.saturated) emit(WIND_FS_MC_COUNTER_SATURATED, WIND_FS_MC_WARNING, NULL, site, 0);
}

void wind_fs_mc_before_alloc(void) {
    if (mc.callback) __builtin_trap();
    if (!mc.initialized) mc.preinit = 1;
}

void wind_fs_mc_after_alloc(void *p, size_t size, size_t align, const WindFsMcSite *site, unsigned flags) {
    if (mc.callback) __builtin_trap();
    if (!mc.initialized) return;
    Entry e = {(uintptr_t)p, size, align, site, 0, flags, 0};
    int was_saturated = mc.saturated;
    if (!p) {
        add(&mc.failed, 1);
        saturation(was_saturated, site);
        emit(WIND_FS_MC_ALLOC_FAILED, WIND_FS_MC_INFO, &e, site, flags);
        return;
    }
    size_t empty;
    if (!align || !aligned(e.address, align) || size > UINTPTR_MAX - e.address || lookup(e.address, &empty) != mc.capacity) {
        add(&mc.failed, 1);
        saturation(was_saturated, site);
        emit(WIND_FS_MC_INVALID_ALLOC_RESULT, WIND_FS_MC_ERROR, &e, site, flags);
        __builtin_trap();
    }
    add(&mc.allocated, 1);
    if (!add(&mc.id, 1)) e.id = mc.id;
    int first_loss = 0;
    if (empty < mc.capacity) {
        store(empty, &e);
        if (!mc.live_saturated) mc.live_saturated = add(&mc.live, 1);
        if (!mc.bytes_saturated) mc.bytes_saturated = add(&mc.bytes, size);
        if (mc.live > mc.peak_live) mc.peak_live = mc.live;
        if (mc.bytes > mc.peak_bytes) mc.peak_bytes = mc.bytes;
    } else {
        flags |= WIND_FS_MC_EVENT_UNTRACKED;
        add(&mc.dropped, 1);
        if (mc.capacity && !mc.table_full) { mc.table_full = 1; first_loss = 1; }
    }
    saturation(was_saturated, site);
    if (first_loss) emit(WIND_FS_MC_TABLE_FULL, WIND_FS_MC_WARNING, &e, site, flags);
    emit(WIND_FS_MC_ALLOC, WIND_FS_MC_NORMAL, &e, site, flags);
}

int wind_fs_mc_before_free(uintptr_t address, size_t shape[2], const WindFsMcSite *site, unsigned flags) {
    if (!address) return 0;
    if (mc.callback) __builtin_trap();
    if (!mc.initialized) { mc.preinit = 1; return 0; }
    size_t slot = lookup(address, NULL);
    Entry e;
    if (slot < mc.capacity) {
        load(slot, &e);
        if (e.flags == flags) { shape[0] = e.size; shape[1] = e.align; return 1; }
    } else {
        e.address = address;
        e.size = e.align = e.id = 0;
        if (!complete()) {
            emit(WIND_FS_MC_UNVERIFIED_RELEASE, WIND_FS_MC_WARNING, &e, site, flags | WIND_FS_MC_EVENT_UNTRACKED);
            return 0;
        }
    }
    emit(WIND_FS_MC_INVALID_RELEASE, WIND_FS_MC_ERROR, &e, site, flags);
    __builtin_trap();
}

void wind_fs_mc_after_free(uintptr_t address, size_t size, size_t align, const WindFsMcSite *site, unsigned flags) {
    if (!address || !mc.initialized) return;
    if (mc.callback) __builtin_trap();
    size_t slot = lookup(address, NULL);
    int was_saturated = mc.saturated;
    Entry e = {address, size, align, NULL, 0, 0, 0};
    if (slot < mc.capacity) {
        load(slot, &e);
        erase(slot);
        if (!mc.live_saturated) --mc.live;
        if (!mc.bytes_saturated) mc.bytes -= e.size;
    } else flags |= WIND_FS_MC_EVENT_UNTRACKED;
    add(&mc.released, 1);
    if (!site) site = e.site;
    saturation(was_saturated, site);
    if (slot < mc.capacity) emit(WIND_FS_MC_RELEASE, WIND_FS_MC_NORMAL, &e, site, flags);
}

typedef struct { int failed, json; } Report;

static void write_bytes(Report *r, const char *s, size_t n) {
    if (r->failed || !n) return;
    mc.callback = 1;
    r->failed = mc.write(mc.user, s, n) != 0;
    mc.callback = 0;
}

static void write_string(Report *r, const char *s) {
    size_t n = 0;
    while (s[n]) ++n;
    write_bytes(r, s, n);
}

static void number(Report *r, uint64_t value) {
    char digits[20];
    size_t i = sizeof digits;
    do { digits[--i] = (char)('0' + value % 10); value /= 10; } while (value);
    write_bytes(r, digits + i, sizeof digits - i);
}

static void quoted(Report *r, const char *s) {
    if (!s) { write_string(r, r->json ? "null" : "<unknown>"); return; }
    write_bytes(r, "\"", 1);
    while (*s && !r->failed) {
        unsigned char c = (unsigned char)*s++;
        if (c == '"' || c == '\\') {
            char esc[] = {'\\', (char)c};
            write_bytes(r, esc, sizeof esc);
        } else if (c < 32 || c == 127) {
            const char *hex = "0123456789abcdef";
            char esc[] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 15]};
            write_bytes(r, esc, sizeof esc);
        } else if (c >= 128) {
            unsigned n = c >= 0xc2 && c <= 0xdf ? 1 : c >= 0xe0 && c <= 0xef ? 2 :
                         c >= 0xf0 && c <= 0xf4 ? 3 : 0;
            unsigned char first = (unsigned char)s[0];
            if ((c == 0xe0 && first < 0xa0) || (c == 0xed && first > 0x9f) ||
                (c == 0xf0 && first < 0x90) || (c == 0xf4 && first > 0x8f)) n = 0;
            unsigned i = 0;
            while (i < n && ((unsigned char)s[i] & 0xc0) == 0x80) ++i;
            if (!n || i != n) write_string(r, "\\ufffd");
            else { write_bytes(r, s - 1, n + 1); s += n; }
        } else write_bytes(r, s - 1, 1);
    }
    write_bytes(r, "\"", 1);
}

static void field(Report *r, const char *key, int first) {
    if (r->json) {
        if (!first) write_bytes(r, ",", 1);
        quoted(r, key);
        write_bytes(r, ":", 1);
    } else {
        if (!first) write_bytes(r, "\n", 1);
        write_string(r, key);
        write_string(r, ": ");
    }
}

static void value(Report *r, const char *key, uint64_t n) { field(r, key, 0); number(r, n); }
static void boolean(Report *r, const char *key, int b) { field(r, key, 0); write_string(r, b ? "true" : "false"); }

static void live_entries(Report *r) {
    field(r, "live_allocations", 0);
    if (r->json) write_bytes(r, "[", 1);
    int first = 1;
    for (size_t i = 0; i < mc.capacity && !r->failed; ++i) if (address_at(i)) {
        Entry e;
        load(i, &e);
        if (r->json) write_string(r, first ? "{" : ",{");
        else write_string(r, "\n  ");
        field(r, "allocation_id", 1); number(r, e.id);
        value(r, "address", e.address);
        value(r, "size", e.size);
        value(r, "alignment", e.align);
        boolean(r, "internal", (e.flags & WIND_FS_MC_EVENT_INTERNAL) != 0);
        value(r, "operation_id", (uintptr_t)e.site);
        value(r, "line", e.site ? e.site->line : 0);
        value(r, "column", e.site ? e.site->column : 0);
        field(r, "file", 0); quoted(r, e.site ? e.site->file : NULL);
        field(r, "function", 0); quoted(r, e.site ? e.site->function : NULL);
        if (r->json) write_bytes(r, "}", 1);
        first = 0;
    }
    if (r->json) write_bytes(r, "]", 1);
    else if (first) write_string(r, "<none>");
}

int wind_fs_mc_report_v1(uint32_t format, uint32_t flags) {
    if (mc.callback) return WIND_FS_MC_E_REENTRANT;
    if (!mc.initialized) return WIND_FS_MC_E_NOT_INITIALIZED;
    if ((format != WIND_FS_MC_TEXT && format != WIND_FS_MC_JSON) || (flags & ~WIND_FS_MC_REPORT_MINIMAL))
        return WIND_FS_MC_E_INVALID;
    if (!mc.write) return WIND_FS_MC_E_NO_WRITER;
    Report r = {.json = format == WIND_FS_MC_JSON};
    write_string(&r, r.json ? "{" : "Wind Freestanding Memcheck\n");
    field(&r, "schema_version", 1); number(&r, 1);
    boolean(&r, "minimal", (flags & WIND_FS_MC_REPORT_MINIMAL) != 0);
    boolean(&r, "coverage_complete", complete());
    boolean(&r, "table_disabled", mc.capacity == 0);
    boolean(&r, "table_full", mc.table_full);
    boolean(&r, "preinit_operations", mc.preinit);
    boolean(&r, "saturated", mc.saturated);
    boolean(&r, "live_count_saturated", mc.live_saturated);
    boolean(&r, "live_bytes_saturated", mc.bytes_saturated);
    value(&r, "capacity", mc.capacity);
    value(&r, "allocations", mc.allocated);
    value(&r, "failed_allocations", mc.failed);
    value(&r, "releases", mc.released);
    value(&r, "untracked_allocations", mc.dropped);
    value(&r, "tracked_live", mc.live);
    value(&r, "tracked_live_bytes", mc.bytes);
    value(&r, "peak_tracked_live", mc.peak_live);
    value(&r, "peak_tracked_bytes", mc.peak_bytes);
    if (!(flags & WIND_FS_MC_REPORT_MINIMAL)) live_entries(&r);
    write_string(&r, r.json ? "}\n" : "\n");
    return r.failed ? WIND_FS_MC_E_WRITE : WIND_FS_MC_OK;
}
