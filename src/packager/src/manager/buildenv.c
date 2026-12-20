// SPDX-License-Identifier: GPL-3.0-only
#include "internal.h"
#include "build/platform.h"

#if defined(__linux__)
#include <unistd.h>

static int probe_build_sandbox(FILE *out) {
    if (geteuid() == 0 || access("/usr/bin/bwrap", X_OK) != 0) return 0;
    char *args[] = {
        "/usr/bin/bwrap", "--unshare-user", "--unshare-pid", "--unshare-net", "--unshare-ipc",
        "--disable-userns", "--cap-drop", "ALL", "--die-with-parent", "--new-session",
        "--clearenv", "--setenv", "PATH", "/usr/bin:/bin", "--setenv", "HOME", "/tmp",
        "--ro-bind", "/usr", "/usr", "--tmpfs", "/usr/local", "--remount-ro", "/usr/local",
        "--ro-bind-try", "/bin", "/bin", "--ro-bind-try", "/lib", "/lib",
        "--ro-bind-try", "/lib64", "/lib64", "--proc", "/proc", "--dev", "/dev",
        "--tmpfs", "/tmp", "--chdir", "/tmp", "--remount-ro", "/",
        "--", "/bin/sh", "-ec",
        "for tool in make cmake meson; do "
        "if command -v \"$tool\" >/dev/null 2>&1; then "
        "printf '  %s: found\\n' \"$tool\"; else printf '  %s: missing\\n' \"$tool\"; fi; done",
        NULL
    };
    char *environment[] = {NULL};
    return wind_spawn_env(args, out, NULL, environment) == 0;
}
#endif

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
    puts("Native build sandbox: unavailable (requires working unprivileged bubblewrap)");
#elif defined(_WIN32) || defined(__APPLE__)
    puts("Native build sandbox: unavailable (requires an isolated VM runner)");
#else
    puts("Native build sandbox: unavailable on this platform");
#endif
}
