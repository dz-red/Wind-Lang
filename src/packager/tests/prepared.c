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
    assert(target && argc >= 2 && argc <= 3);
    strcpy(p.name, "desktopcalc");
    strcpy(p.ffi.target, target);
    api.count = 1;
    WpkFunction *f = api.functions;
    strcpy(f->name, "scale");
    strcpy(f->symbol, "scale");
    f->count = f->exported = 1;
    f->result.kind = f->args[0].kind = WP_INT;
    char *data = wpk_api_encode(&api, target);
    FILE *out = fopen(WPK_API_FILE, "wb");
    assert(data && out && fputs(data, out) >= 0 && !fclose(out));
    assert(wpk_digest(NULL, data, p.ffi.api));
    free(data);
    strcpy(p.digest, p.ffi.api);
    for (int i = 1; i < argc; ++i) {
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
