// SPDX-License-Identifier: GPL-3.0-only
#include "memcheck.h"
#include "wind_path.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

WindMcMetrics wind_mc_metrics;
_Thread_local const WindMcSite *wind_mc_site;
static int json, strict, reported;
static FILE *output;
static const char *output_path;

#if WIND_MEMCHECK >= 2
typedef struct Resource {
    struct Resource *next;
    const char *kind;
    uintptr_t key;
    size_t id;
    const WindMcSite *site;
} Resource;
enum { RESOURCE_BUCKETS = 256 };
#ifdef WIND_THREADS
#include "hosted_sync.h"
static WindLock resource_lock = WIND_LOCK_INIT;
static void release_resources(WindLock **lock) { wind_unlock(*lock); }
#define RESOURCE_GUARD WindLock *guard __attribute__((cleanup(release_resources))) = &resource_lock; wind_lock(guard)
#else
#define RESOURCE_GUARD ((void)0)
#endif
static Resource *resources[RESOURCE_BUCKETS];
static size_t opened, closed, active, peak_resources, errors;
static int incomplete;
static const char *contract_error;
static const WindMcSite *error_site;

static Resource **resource_slot(const char *kind, uintptr_t key) {
    Resource **r = &resources[(key ^ (key >> 8)) % RESOURCE_BUCKETS];
    while (*r && ((*r)->key != key || strcmp((*r)->kind, kind))) r = &(*r)->next;
    return r;
}

static void record_error(const char *message) {
    if (!errors) { contract_error = message; error_site = wind_mc_site; }
    ++errors;
}

void wind_mc_resource_error(const char *message) {
    RESOURCE_GUARD;
    record_error(message);
}

void wind_mc_resource_open(const char *kind, uintptr_t key) {
    RESOURCE_GUARD;
    Resource **slot = resource_slot(kind, key);
    if (*slot) { record_error("duplicate resource registration"); return; }
    Resource *r = malloc(sizeof *r);
    if (!r) { incomplete = 1; return; }
    *r = (Resource){NULL, kind, key, ++opened, wind_mc_site};
    *slot = r;
    if (++active > peak_resources) peak_resources = active;
}

void wind_mc_resource_close(const char *kind, uintptr_t key) {
    RESOURCE_GUARD;
    Resource **slot = resource_slot(kind, key);
    Resource *r = *slot;
    if (!r) {
        if (!incomplete) record_error("resource released without a matching acquisition");
        return;
    }
    *slot = r->next;
    free(r);
    ++closed;
    --active;
}
#endif

#if WIND_MEMCHECK >= 3
enum { MAX_PATHS = 16, MAX_DEPTH = 16 };
typedef struct {
    const WindMcSite *sites[MAX_DEPTH];
    const char *root;
    size_t bytes, count;
    int truncated;
} Retention;
static Retention paths[MAX_PATHS];
static size_t path_count;
static size_t live_count, garbage_count;

WindMcSiteGuard wind_mc_site_enter(const WindMcSite *site) {
    WindMcSiteGuard guard = {wind_mc_site, 1};
    wind_mc_site = site;
    return guard;
}

void wind_mc_site_leave(WindMcSiteGuard *guard) {
    if (guard->active) wind_mc_site = guard->previous;
    guard->active = 0;
}

int wind_mc_path_available(int reachable) { return (reachable ? live_count : garbage_count) < MAX_PATHS / 2; }

void wind_mc_path(size_t bytes, const WindMcSite *const *path, size_t count, const char *root, int truncated, int reachable) {
    if (!wind_mc_path_available(reachable)) return;
    if (reachable) ++live_count;
    else ++garbage_count;
    Retention *r = &paths[path_count++];
    r->bytes = bytes;
    r->root = root;
    r->count = count > MAX_DEPTH ? MAX_DEPTH : count;
    r->truncated = truncated || count > MAX_DEPTH;
    memcpy(r->sites, path, r->count * sizeof *path);
}
#endif

void wind_mc_reserved(void) {
    WindMcMetrics *m = &wind_mc_metrics;
    size_t bytes = m->pages + m->index + m->large_headers + m->large_payload + m->temporary;
    if (bytes > m->peak_reserved) m->peak_reserved = bytes;
}

static void json_string(FILE *f, const char *s) {
    if (!s) { fputs("null", f); return; }
    fputc('"', f);
    while (*s) {
        unsigned char c = (unsigned char)*s++;
        if (c == '\\' || c == '"') { fputc('\\', f); fputc(c, f); }
        else if (c < 32) fprintf(f, "\\u%04x", c);
        else if (c >= 128) {
            unsigned n = c >= 0xc2 && c <= 0xdf ? 1 : c >= 0xe0 && c <= 0xef ? 2 :
                         c >= 0xf0 && c <= 0xf4 ? 3 : 0;
            unsigned first = (unsigned char)s[0];
            if ((c == 0xe0 && first < 0xa0) || (c == 0xed && first > 0x9f) ||
                (c == 0xf0 && first < 0x90) || (c == 0xf4 && first > 0x8f)) n = 0;
            unsigned i = 0;
            while (i < n && ((unsigned char)s[i] & 0xc0) == 0x80) ++i;
            if (!n || i != n) fputs("\\ufffd", f);
            else { fputc(c, f); for (i = 0; i < n; ++i) fputc((unsigned char)*s++, f); }
        } else fputc(c, f);
    }
    fputc('"', f);
}

#if WIND_MEMCHECK >= 2
static void site_out(FILE *f, const WindMcSite *site) {
    if (!site) { fputs(json ? "null" : "unknown location", f); return; }
    if (json) {
        fprintf(f, "{\"operation_id\":%u,\"file\":", site->id);
        json_string(f, site->file);
        fprintf(f, ",\"line\":%d,\"column\":%d,\"function\":", site->line, site->column);
        json_string(f, site->function);
        fputc('}', f);
    } else fprintf(f, "%s:%d:%d (%s; operation %u)", site->file ? site->file : "<unknown>",
                   site->line, site->column, site->function ? site->function : "unknown function", site->id);
}
#endif

static void event(FILE *f, const char *level, const char *code, const char *message, int *first) {
    if (json) {
        fprintf(f, "%s{\"severity\":\"%s\",\"code\":\"%s\",\"message\":", *first ? "" : ",", level, code);
        json_string(f, message);
        fputc('}', f);
    } else fprintf(f, "%s [%s]: %s\n", level, code, message);
    *first = 0;
}

static int report(int status, const char *reason, int minimal) {
    if (reported++) return status;
    FILE *f = output ? output : stderr;
    const char *levels[] = {"off", "basic", "standard", "full"};
    WindMcMetrics *m = &wind_mc_metrics;
    int warning = 0, error = 0;
#if WIND_MEMCHECK >= 2
    error = errors != 0;
    warning = incomplete || active != 0 || (m->snapshot && m->garbage_bytes >= 1024 * 1024 && m->garbage > m->live);
#endif
    int exit_status = !status && strict && (error || (strict == 2 && warning)) ? 3 : status;
    if (json) fprintf(f, "{\"schema_version\":1,\"level\":\"%s\",\"status\":%d,\"exit_status\":%d,\"reason\":",
                      levels[WIND_MEMCHECK], status, exit_status);
    else fprintf(f, "Wind Memcheck (%s), status %d: %s%s\n", levels[WIND_MEMCHECK], status, reason, minimal ? " (minimal report)" : "");
    if (json) {
        json_string(f, reason);
        fprintf(f, ",\"minimal\":%s,\"memory\":{", minimal ? "true" : "false");
    }
#define METRIC(name, value) fprintf(f, json ? "\"" name "\":%zu," : "  " name ": %zu\n", (size_t)(value))
    METRIC("allocations", m->allocations);
    METRIC("failed_allocations", m->failed);
    METRIC("sweep_frees", m->sweep);
    METRIC("destroy_frees", m->destroy);
    METRIC("requested_bytes", m->snapshot ? m->snapshot_current : m->current);
    METRIC("peak_requested_bytes", m->peak);
    METRIC("reserved_page_bytes", m->snapshot ? m->snapshot_pages : m->pages);
    METRIC("index_bytes", m->snapshot ? m->snapshot_index : m->index);
    METRIC("large_block_header_bytes", m->snapshot ? m->snapshot_headers : m->large_headers);
    METRIC("large_block_payload_bytes", m->snapshot ? m->snapshot_large_payload : m->large_payload);
    METRIC("temporary_metadata_bytes", m->snapshot ? m->snapshot_temporary : m->temporary);
    METRIC("peak_reserved_bytes", m->peak_reserved);
    METRIC("collections", m->collections);
    fprintf(f, json ? "\"collection_ns\":%" PRIu64 ",\"max_pause_ns\":%" PRIu64 "}" :
             "  collection_ns: %" PRIu64 "\n  max_pause_ns: %" PRIu64 "\n", m->collection_ns, m->max_pause_ns);
#undef METRIC
#if WIND_MEMCHECK >= 2
    if (json) fputs(",\"reachability\":", f);
    if (m->snapshot) fprintf(f, json ? "{\"live\":%zu,\"garbage\":%zu,\"live_bytes\":%zu,\"garbage_bytes\":%zu}" :
               "  reachable: %zu objects; pending sweep: %zu objects (%zu and %zu bytes)\n",
               m->live, m->garbage, m->live_bytes, m->garbage_bytes);
    else fputs(json ? "null" : "  reachability unavailable\n", f);
    fprintf(f, json ? ",\"resources\":{\"opened\":%zu,\"closed\":%zu,\"active\":%zu,\"peak\":%zu,\"errors\":%zu,\"complete\":%s}"
                    : "  resources: opened %zu, closed %zu, active %zu (peak %zu); contract errors: %zu; complete: %s\n",
            opened, closed, active, peak_resources, errors, incomplete ? "false" : "true");
    if (errors) {
        if (json) fputs(",\"first_resource_error\":{\"message\":", f);
        else fputs("  first resource error: ", f);
        if (json) { json_string(f, contract_error); fputs(",\"site\":", f); }
        else fprintf(f, "%s at ", contract_error);
        site_out(f, error_site);
        fputs(json ? "}" : "\n", f);
    }
#endif
#if WIND_MEMCHECK >= 3
    if (!minimal) {
        if (json) fputs(",\"retention_samples\":[", f);
        for (size_t i = 0; i < path_count; ++i) {
            Retention *r = &paths[i];
            if (json) {
                fprintf(f, "%s{\"bytes\":%zu,\"truncated\":%s,\"root\":", i ? "," : "", r->bytes,
                    r->truncated ? "true" : "false");
                json_string(f, r->root);
                fprintf(f, ",\"reachable\":%s,\"path\":[", r->root ? "true" : "false");
            } else fprintf(f, "  retention sample: %zu bytes, %s%s\n", r->bytes, r->root ? r->root : "unknown root",
                           r->truncated ? " (partial path)" : "");
            for (size_t j = r->count; j-- > 0;) {
                if (json && j + 1 != r->count) fputc(',', f);
                if (!json) fputs("    ", f);
                site_out(f, r->sites[j]);
                if (!json) fputc('\n', f);
            }
            if (json) fputs("]}", f);
        }
        if (json) fputs("],\"active_resources\":[", f);
        int comma = 0;
        for (size_t i = 0; i < RESOURCE_BUCKETS; ++i) for (Resource *r = resources[i]; r; r = r->next) {
            if (json) {
                fprintf(f, "%s{\"id\":%zu,\"kind\":", comma ? "," : "", r->id);
                json_string(f, r->kind);
                fputs(",\"site\":", f);
            } else fprintf(f, "  active %s #%zu at ", r->kind, r->id);
            site_out(f, r->site);
            fputs(json ? "}" : "\n", f);
            comma = 1;
        }
        if (json) fputc(']', f);
    }
#endif
    if (json) fputs(",\"events\":[", f);
    int first = 1;
    event(f, minimal ? "INFO" : "NORMAL", minimal ? "partial-report" : "memory-summary",
          minimal ? "snapshot skipped on abrupt exit" : "memory counters captured", &first);
    if (m->failed) event(f, "INFO", "allocation-failure", "a managed allocation failed", &first);
#if WIND_MEMCHECK >= 2
    if (active) event(f, "WARNING", "active-resources", "tracked resources remain open at exit", &first);
    if (incomplete) event(f, "WARNING", "resource-tracking-incomplete", "resource metadata allocation failed", &first);
    if (m->snapshot && m->garbage_bytes >= 1024 * 1024 && m->garbage > m->live)
        event(f, "WARNING", "pending-garbage", "at least 1 MiB and more unreachable than reachable objects at snapshot", &first);
    if (errors) event(f, "ERROR", "resource-contract", "a tracked resource operation violated its contract", &first);
#endif
    if (json) fputs("]}\n", f);
    int failed = ferror(f);
    if (output) { if (fclose(f)) failed = 1; }
    else if (fflush(f)) failed = 1;
    if (failed) fputs("Wind: cannot write memcheck report\n", stderr);
#if WIND_MEMCHECK >= 2
    if (!minimal) for (size_t i = 0; i < RESOURCE_BUCKETS; ++i) {
        while (resources[i]) {
            Resource *r = resources[i];
            resources[i] = r->next;
            free(r);
        }
    }
#endif
    return exit_status;
}

static void fallback(void) { (void)report(1, "abrupt-exit", 1); }

void wind_mc_init(int format, int severity, const char *path) {
    json = format;
    strict = severity;
    output_path = path;
    if (output_path) {
        output = wind_fopen(output_path, "wb");
        if (!output) fprintf(stderr, "Wind: cannot open memcheck report '%s'; using stderr\n", output_path);
    }
    if (output && setvbuf(output, NULL, _IONBF, 0))
        fputs("Wind: cannot disable memcheck report buffering\n", stderr);
    if (atexit(fallback)) fputs("Wind: cannot register memcheck exit handler\n", stderr);
}

int wind_mc_finish(int status, const char *reason) { return report(status, reason, 0); }
void wind_mc_abort(const char *reason) { (void)report(1, reason, 1); }
