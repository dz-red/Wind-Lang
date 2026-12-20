// SPDX-License-Identifier: GPL-3.0-only
#include "internal.h"
#include "build/platform.h"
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

WpkStatus wpk_run_source_build(const char *root, const WpkSourceBuild *build, FILE *archive, WpkError *error) {
    if (!wpk_build_valid(build)) return wpk_error(error, "Invalid native build plan");
#if defined(__linux__)
    if (!build_sandbox_available())
        return wpk_error(error, "Native source build requires a supported Linux ABI and unprivileged bubblewrap, prlimit and timeout");
    char *args[] = {
        "/usr/bin/prlimit", "--fsize=268435456:268435456", "--as=1610612736:1610612736", "--nofile=256:256", "--",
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
        "path=/work/$2; test -f \"$path\" && test ! -L \"$path\" || exit 126; "
        "if test \"$(head -c 7 -- \"$path\")\" = '!<thin>'; then "
        "cd -- \"$(dirname -- \"$path\")\"; thin=$(mktemp .wndpkg-thin.XXXXXXXX); cp -- \"$path\" \"$thin\"; "
        "printf 'CREATE /tmp/wndpkg-archive.a\\nADDLIB %s\\nSAVE\\nEND\\n' \"$thin\" | ar -M >/tmp/ar.log 2>&1; "
        "path=/tmp/wndpkg-archive.a; fi; "
        "exec /usr/bin/cat -- \"$path\"",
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
    (void)root;
    (void)archive;
    return wpk_error(error, "Native source build requires a configured isolated VM runner on this platform");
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
    puts("Native build sandbox: unavailable (requires an isolated VM runner)");
#else
    puts("Native build sandbox: unavailable on this platform");
#endif
}

static int read_requirement(FILE *file, char *value, size_t size, const char *allowed) {
    if (!fgets(value, (int)size, file)) return 0;
    size_t length = strspn(value, allowed);
    if (!length || (strcmp(value + length, "\n") && strcmp(value + length, "\r\n"))) return 0;
    value[length] = '\0';
    return 1;
}

static const char *system_hint(const char *library, char hint[128]) {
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

WpkStatus wpk_check_system_binding(const char *root, const WpkPackage *package, const char *stage, WpkError *error) {
    if (!*package->binding || package->nartifacts) return WPK_OK;
    char wind[WPK_PATH];
    if (wpk_wind_path(wind, error) != WPK_OK) return WPK_ERROR;
    char requirements[WPK_PATH];
    if (!wpk_join(requirements, stage, "binding-requirements"))
        return wpk_error(error, "System dependency probe path is too long");
    FILE *out = wpk_open_new(requirements);
    if (!out) return wpk_error(error, "Cannot create a temporary file for WindBind requirements");
    char *inspect[] = {wind, "--internal-wndpkg-binding-requirements-v3", (char *)root,
                      (char *)package->binding, NULL};
    char header[256], library[244];
    const char *names = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.+-";
    int ok = wind_spawn_env(inspect, out, NULL, NULL) == 0;
    if (fclose(out)) ok = 0;
    out = ok ? wpk_open_read(requirements) : NULL;
    ok = out &&
             read_requirement(out, header, sizeof header, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_./-") &&
             read_requirement(out, library, sizeof library, names) && fgetc(out) == EOF && !ferror(out);
    if (out) fclose(out);
    wpk_remove(requirements, 0);
    if (!ok) return wpk_error(error, "Cannot read validated system requirements for '%s'", package->name);

    char input[WPK_PATH], output[WPK_PATH], flag[sizeof library + 2];
    if (!wpk_join(input, stage, "dependency.c") || !wpk_join(output, stage, "dependency.exe"))
        return wpk_error(error, "System dependency probe path is too long");
    FILE *source = wpk_open_new(input);
    if (!source) return wpk_error(error, "Cannot create system dependency probe");
    ok = fprintf(source, "#include <%s>\nint main(void) { return 0; }\n", header) > 0;
    if (fclose(source)) ok = 0;
    if (ok) {
        snprintf(flag, sizeof flag, "-l%s", library);
        char *compile[] = {"gcc", input, flag, "-o", output, NULL};
#if defined(__linux__)
        char temp[sizeof "TMPDIR=" + WPK_PATH];
        snprintf(temp, sizeof temp, "TMPDIR=%s", stage);
        char *environment[] = {"PATH=/usr/bin:/bin", "LC_ALL=C", temp, NULL};
        ok = wind_spawn_env(compile, NULL, NULL, environment) == 0;
#else
        ok = wind_spawn(compile, NULL, 1) == 0;
#endif
    }
    wpk_remove(input, 0);
    wpk_remove(output, 0);
    if (ok) return WPK_OK;
    char hint_text[128];
    const char *hint = system_hint(library, hint_text);
    if (hint) return wpk_error(error, "Missing system dependency for '%s': <%s> and -l%s. Install with: %s",
                               package->name, header, library, hint);
    return wpk_error(error, "Missing system dependency or GCC toolchain for '%s': <%s> and -l%s",
                     package->name, header, library);
}
