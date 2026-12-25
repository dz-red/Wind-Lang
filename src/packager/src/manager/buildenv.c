// SPDX-License-Identifier: GPL-3.0-only
#include "internal.h"
#include "build/platform.h"
#include <stdlib.h>
#include <string.h>

#if defined(__linux__) || defined(__APPLE__)
#include <unistd.h>
#endif

#if defined(__linux__)
static int build_sandbox_available(void) {
    return wpk_native_target() && geteuid() != 0 && access("/usr/bin/bwrap", X_OK) == 0 &&
           access("/usr/bin/prlimit", X_OK) == 0 && access("/usr/bin/timeout", X_OK) == 0;
}

static int probe_build_sandbox(FILE *out) {
    if (!build_sandbox_available()) return 0;
    char *args[] = {
        "/usr/bin/bwrap", "--unshare-user", "--unshare-pid", "--unshare-net", "--unshare-ipc",
        "--disable-userns", "--cap-drop", "ALL", "--die-with-parent", "--new-session",
        "--clearenv", "--setenv", "PATH", "/usr/bin:/bin", "--setenv", "HOME", "/tmp",
        "--ro-bind", "/usr", "/usr", "--tmpfs", "/usr/local", "--remount-ro", "/usr/local",
        "--ro-bind-try", "/bin", "/bin", "--ro-bind-try", "/lib", "/lib",
        "--ro-bind-try", "/lib64", "/lib64", "--proc", "/proc", "--dev", "/dev",
        "--tmpfs", "/tmp", "--chdir", "/tmp", "--remount-ro", "/",
        "--", "/bin/sh", "-ec",
        "for tool in gcc make cmake meson ninja; do "
        "if command -v \"$tool\" >/dev/null 2>&1; then "
        "printf '  %s: found\\n' \"$tool\"; else printf '  %s: missing\\n' \"$tool\"; fi; done",
        NULL
    };
    char *environment[] = {NULL};
    return wind_spawn_env(args, out, NULL, environment) == 0;
}
#endif

int wpk_vm(char **arguments, FILE *output) {
#if defined(_WIN64) || defined(__APPLE__)
    char *python = getenv("WNDPKG_VM_PYTHON"), *runner = getenv("WNDPKG_VM_RUNNER");
    if (!wpk_absolute(python) || !wpk_absolute(runner) ||
        wpk_kind(python) != WPK_FILE || wpk_kind(runner) != WPK_FILE) return 0;
    char *argv[512] = {python, "-I", runner, (char *)wpk_native_target()};
    if (!argv[3]) return 0;
    int i = 4;
    while (*arguments) {
        if (i == 511) return 0;
        argv[i++] = *arguments++;
    }
    return !wind_spawn_env(argv, output, NULL, NULL);
#else
    (void)arguments; (void)output;
    return 0;
#endif
}

WpkStatus wpk_verify_runtime_links(const WpkSelection *plan, WpkError *error) {
#if defined(__linux__)
    enum { LIMIT = 128 };
    char *args[80 + 4 * LIMIT] = {
        "/usr/bin/prlimit", "--cpu=45:45", "--as=1610612736:1610612736", "--nofile=256:256",
        "--fsize=67108864:67108864", "--", "/usr/bin/timeout", "--kill-after=3", "45",
        "/usr/bin/bwrap", "--unshare-user", "--unshare-pid", "--unshare-net", "--unshare-ipc",
        "--disable-userns", "--cap-drop", "ALL", "--die-with-parent", "--new-session", "--clearenv",
        "--setenv", "PATH", "/usr/bin:/bin", "--ro-bind", "/usr", "/usr", "--tmpfs", "/usr/local",
        "--remount-ro", "/usr/local", "--ro-bind-try", "/bin", "/bin", "--ro-bind-try", "/lib", "/lib",
        "--ro-bind-try", "/lib64", "/lib64", "--dev", "/dev", "--proc", "/proc",
        "--size", "67108864", "--tmpfs", "/tmp", "--chdir", "/tmp"
    };
    int n = 0, count = 0;
    int required[LIMIT] = {0};
    while (args[n]) n++;
    char (*paths)[WPK_PATH] = calloc(2 * LIMIT, sizeof *paths);
    if (!paths) return wpk_error(error, "Cannot allocate runtime validation paths");
    int ok = 1;
    for (size_t i = 0; ok && i < plan->count; i++) {
        const WpkPackage *p = plan->items + i;
        for (size_t j = 0; j < p->nartifacts; j++) {
            const WpkArtifact *a = p->artifacts + j;
            if (!wpk_shared(a->path)) continue;
            char root[WPK_PATH];
            if (count == LIMIT || wpk_package_root(plan, p, root, error) != WPK_OK ||
                !wpk_join(paths[count], root, a->path) || !wpk_join(paths[LIMIT+count], "/bundle", a->path + 4)) {
                ok = 0;
                break;
            }
            required[count] = p->ndeps != 0;
            for (int k = 0; k < count; k++) if (!wpk_case_order(paths[LIMIT+k], paths[LIMIT+count])) ok = 0;
            args[n++] = "--ro-bind";
            args[n++] = paths[count];
            args[n++] = paths[LIMIT+count++];
        }
    }
    if (ok && count) {
        char *link[] = {"--remount-ro", "/", "--", "/usr/bin/gcc", "-o", "/tmp/check", "-x", "c",
                        "/dev/null", "-x", "none", "-nostartfiles",
                        "-Wl,-e,0,--no-as-needed,--no-allow-shlib-undefined,-rpath-link,/bundle"};
        memcpy(args + n, link, sizeof link);
        n += sizeof link / sizeof *link;
        char *empty[] = {NULL};
        for (int j = 0; ok && j < count; j++) {
            if (!required[j]) continue;
            args[n] = paths[LIMIT+j];
            ok = wind_spawn_env(args, NULL, NULL, empty) == 0;
        }
    }
    free(paths);
    if (!ok) return wpk_error(error, "Conflicting runtime names or unresolved shared library symbols");
#else
    (void)plan; (void)error;
#endif
    return WPK_OK;
}

WpkStatus wpk_run_source_build(const char *root, const WpkSourceBuild *build, const char *scratch, FILE *archive, WpkError *error) {
    if (!wpk_build_valid(build)) return wpk_error(error, "Invalid native build plan");
#if defined(__linux__)
    (void)scratch;
    if (!build_sandbox_available())
        return wpk_error(error, "Native source build requires a supported Linux ABI and unprivileged bubblewrap, prlimit and timeout");
    char *args[] = {
        "/usr/bin/prlimit", "--cpu=120:120", "--fsize=268435456:268435456", "--as=1610612736:1610612736", "--nofile=256:256", "--",
        "/usr/bin/timeout", "--kill-after=5", "120",
        "/usr/bin/bwrap", "--unshare-user", "--unshare-pid", "--unshare-net", "--unshare-ipc",
        "--disable-userns", "--cap-drop", "ALL", "--die-with-parent", "--new-session",
        "--clearenv", "--setenv", "PATH", "/usr/bin:/bin", "--setenv", "HOME", "/work",
        "--setenv", "CC", "/usr/bin/gcc", "--setenv", "LC_ALL", "C",
        "--ro-bind", "/usr", "/usr", "--tmpfs", "/usr/local", "--remount-ro", "/usr/local",
        "--ro-bind-try", "/bin", "/bin", "--ro-bind-try", "/lib", "/lib",
        "--ro-bind-try", "/lib64", "/lib64", "--proc", "/proc", "--dev", "/dev",
        "--ro-bind", (char *)root, "/source", "--size", "268435456", "--tmpfs", "/work",
        "--size", "67108864", "--tmpfs", "/tmp", "--chdir", "/work", "--remount-ro", "/",
        "--", "/bin/sh", "-ec",
        "exec </dev/null; command -v \"$1\" >/dev/null && command -v gcc >/dev/null || exit 125; "
        "test \"$1\" = make || command -v ninja >/dev/null || exit 125; "
        "case \"$1\" in "
        "make) make -f /source/Makefile VPATH=/source CC=/usr/bin/gcc;; "
        "cmake) cmake -S /source -B /work -G Ninja -DCMAKE_BUILD_TYPE=Release; cmake --build /work;; "
        "meson) meson setup /work /source --buildtype=release; meson compile -C /work;; "
        "esac >/tmp/build.log 2>&1; "
        "path=/work/$2; test -f \"$path\" && test ! -L \"$path\" && test \"$(realpath \"$path\")\" = \"$path\" || exit 126; "
        "if test \"$(head -c 7 -- \"$path\")\" = '!<thin>'; then "
        "cd -- \"$(dirname -- \"$path\")\"; thin=$(mktemp .wndpkg-thin.XXXXXXXX); cp -- \"$path\" \"$thin\"; "
        "printf 'CREATE /tmp/wndpkg-archive.a\\nADDLIB %s\\nSAVE\\nEND\\n' \"$thin\" | ar -M >/tmp/ar.log 2>&1; "
        "path=/tmp/wndpkg-archive.a; fi; "
        "exec cat -- \"$path\"",
        "wndpkg-build", (char *)build->system, (char *)build->output, NULL
    };
    char *environment[] = {NULL};
    int status = wind_spawn_env(args, archive, NULL, environment);
    if (status == 125) return wpk_error(error, "Missing %s, GCC or required Ninja in the native build sandbox", build->system);
    if (status == 126) return wpk_error(error, "Source build did not produce the declared archive: %s", build->output);
    if (status != 0)
        return wpk_error(error, "Isolated %s build failed (status %d)", build->system, status);
    return WPK_OK;
#else
    char *args[] = {"build", (char *)root, (char *)build->system, (char *)build->output, (char *)scratch, NULL};
    return wpk_vm(args, archive) ? WPK_OK : wpk_error(error, "Disposable VM build unavailable or failed");
#endif
}

void wpk_build_doctor(void) {
#if defined(__linux__)
    FILE *probe = wind_temp_stream();
    if (probe) {
        int ok = probe_build_sandbox(probe) && fseek(probe, 0, SEEK_SET) == 0;
        if (ok) {
            puts("Native build sandbox: bubblewrap probe passed (network isolated)");
            char line[64];
            while (fgets(line, sizeof line, probe)) fputs(line, stdout);
        }
        fclose(probe);
        if (ok) return;
    }
    puts("Native build sandbox: unavailable (requires a supported Linux ABI, unprivileged bubblewrap, prlimit and timeout)");
#elif defined(_WIN32) || defined(__APPLE__)
    char *args[] = {"doctor", NULL};
    FILE *result = wind_temp_stream();
    int ok = result && wpk_vm(args, result);
    if (result) fclose(result);
    puts(ok ? "Native build sandbox: disposable VM probe passed" : "Native build sandbox: unavailable (requires an isolated VM runner)");
#else
    puts("Native build sandbox: unavailable on this platform");
#endif
}

const char *wpk_system_hint(const char *library, char hint[128]) {
    static const struct {
        const char *name;
        const char *packages[8];
    } known[] = {
        {"z", {"zlib1g-dev", "zlib-devel", "zlib", "zlib-dev", "zlib-devel", "zlib", "zlib", "zlib"}},
        {"sqlite3", {"libsqlite3-dev", "sqlite-devel", "sqlite", "sqlite-dev", "sqlite-devel", "sqlite", "sqlite3", "sqlite3"}},
        {"ssl", {"libssl-dev", "openssl-devel", "openssl", "openssl-dev", "openssl-devel", "openssl@3", "openssl3", "openssl"}},
        {"crypto", {"libssl-dev", "openssl-devel", "openssl", "openssl-dev", "openssl-devel", "openssl@3", "openssl3", "openssl"}},
        {"curl", {"libcurl4-openssl-dev", "libcurl-devel", "curl", "curl-dev", "libcurl-devel", "curl", "curl", "curl"}}
    };
    static const char *const commands[] = {
        "sudo apt install", "sudo dnf install", "sudo pacman -S", "sudo apk add",
        "sudo xbps-install -S", "brew install", "sudo port install", "vcpkg install"
    };
    const char *name = NULL;
    int manager = -1;
#if defined(__linux__)
    FILE *file = fopen("/etc/os-release", "r");
    if (!file) return NULL;
    char line[256];
    while (fgets(line, sizeof line, file)) {
        if (strncmp(line, "ID=", 3)) continue;
        char *id = line + 3;
        id[strcspn(id, "\r\n")] = '\0';
        size_t n = strlen(id);
        if (n >= 2 && id[0] == '"' && id[n - 1] == '"') { id[n - 1] = '\0'; ++id; }
        if (!strcmp(id, "debian") || !strcmp(id, "ubuntu")) manager = 0;
        else if (!strcmp(id, "fedora") || !strcmp(id, "rhel")) manager = 1;
        else if (!strcmp(id, "arch")) manager = 2;
        else if (!strcmp(id, "alpine")) manager = 3;
        else if (!strcmp(id, "void")) manager = 4;
        break;
    }
    fclose(file);
#elif defined(__APPLE__)
    if (access("/opt/local/bin/port", X_OK) == 0) manager = 6;
    else if (access("/opt/homebrew/bin/brew", X_OK) == 0 || access("/usr/local/bin/brew", X_OK) == 0) manager = 5;
#elif defined(_WIN32)
    manager = 7;
#endif
    if (manager < 0) return NULL;
    for (size_t i = 0; i < sizeof known / sizeof known[0]; ++i)
        if (!strcmp(known[i].name, library)) name = known[i].packages[manager];
    if (!name) return NULL;
    snprintf(hint, 128, "%s %s", commands[manager], name);
    return hint;
}

