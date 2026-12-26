// SPDX-License-Identifier: GPL-3.0-only
#include "internal.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    static WpkApi api;
    static WpkPackage p;
    WpkError error = {0};
    WpkSelection selection = {.items = &p, .count = 1};
    const char *target = wpk_native_target();
    int first = argc > 1 && !strcmp(argv[1], "--extended") ? 2 : 1;
    assert(target && argc > first && argc <= first + 2);
    strcpy(p.name, "desktopcalc");
    strcpy(p.ffi.target, target);
    if (first == 2) {
        api.ntypes = 1;
        api.types[0] = (WpkNamedType){
            .name = "counter", .c_name = "counter", .create = "counter_create",
            .close = "counter_close", .kind = WP_HANDLE
        };
        const WpkFunction extended[] = {
            {.name = "counter_close", .symbol = "counter_close", .exported = 1, .count = 1,
             .result = {WP_VOID}, .args = {{WP_HANDLE}}},
            {.name = "counter_create", .symbol = "counter_create", .exported = 1,
             .count = 4, .result = {WP_INT},
             .args = {{WP_CSTR}, {WP_SIZE}, {WP_OUT_HANDLE}, {WP_NULL_CSTR_OUT}}, .lengths = {2}},
            {.name = "counter_read", .symbol = "counter_read", .exported = 1, .count = 1,
             .result = {WP_INT}, .args = {{WP_CONST_HANDLE}}},
            {.name = "roundtrip", .symbol = "roundtrip", .exported = 1, .count = 1,
             .result = {WP_UINT}, .args = {{WP_UINT}}},
        };
        memcpy(api.functions, extended, sizeof extended);
        api.count = sizeof extended / sizeof *extended;
    }
    WpkFunction *f = &api.functions[api.count++];
    strcpy(f->name, "scale");
    strcpy(f->symbol, "scale");
    f->count = f->exported = 1;
    f->result.kind = f->args[0].kind = WP_INT;
    assert(wpk_api_valid(&api, 0));
    char *data = wpk_api_encode(&api, target);
    FILE *out = fopen(WPK_API_FILE, "wb");
    assert(data && out && fputs(data, out) >= 0 && !fclose(out));
    assert(wpk_digest(NULL, data, p.ffi.api));
    free(data);
    strcpy(p.digest, p.ffi.api);
    for (int i = first; i < argc; ++i) {
        WpkArtifact *a = &p.artifacts[p.nartifacts++];
        assert(strlen(argv[i]) < sizeof a->path);
        strcpy(a->path, argv[i]);
        strcpy(a->target, target);
        FILE *file = fopen(a->path, "rb");
        assert(file && wpk_digest(file, NULL, a->digest) && !fclose(file));
    }
    assert(wpk_plan_digest(&p, p.ffi.plan));
    out = fopen("wind.plan.toml", "wb");
    assert(out && wpk_catalog_write(out, &selection, &error) == WPK_OK && !fclose(out));
    return 0;
}
