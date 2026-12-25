// SPDX-License-Identifier: GPL-3.0-only

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wndpkg/manager.h"
#include "internal.h"
#include "manager/remote.h"
#include "wind_path.h"

static void print_help(const char *program_name) {
    printf("Usage: %s <command> [options]\n\n", program_name);

    printf("Commands:\n");
    puts("  lock combine NEW-FILE LOCK LOCK ...");
    puts("  ffi generate --target TRIPLE [--spec FILE] [--check]");
    puts("  publish ARCHIVE URL          Print an unsigned registry entry for review (offline)");
    printf("  install <directory>         Install a local package snapshot\n");
    printf("  install <package>[@<range>] Select an offline or registry package\n");
    printf("  install <https-url>#<commit> Install a pinned Git snapshot\n");
    printf("  install -f <file>           Install from a local TOML requirements file\n");
    printf("  upgrade <package>           Upgrade a package\n");
    printf("  upgrade <package>@<version> Upgrade to a specific version\n");
    printf("  downgrade <package>@<version> Downgrade a package\n");
    printf("  uninstall <package>         Uninstall a package\n");
    printf("  list | doctor [--recover] | gc\n");
    printf("  clean                        Remove downloaded archives from the cache\n");
    printf("  store init | register | unregister [LOCK]\n");
    printf("  registry add ID URL PUBLIC-KEY MIN-GENERATION\n");
    printf("  registry rotate ID PUBLIC-KEY MIN-GENERATION --confirm-key-rotation\n");
    printf("  registry disable | enable ID\n");
    printf("  registry list | sync ID | search QUERY | info NAME\n");
    puts("  registry official | registry check INDEX");

    printf("\nOptions:\n");
    printf("  -h, --help                  Show this help message\n");
    printf("  --path <directory>          Set the package directory\n");
    puts("  --local | --global          Select an environment");
    puts("  --registry ID                Select an explicitly trusted registry");
    puts("  --offline                    Use verified local data only");
    puts("  --dry-run                    Show the plan without writing to disk");
    puts("Use the same absolute WNDPKG_STORE when invoking Wind with a custom store.");
}

static int fail(const char *message) {
    fprintf(stderr, "wndpkg: %s\n", message);
    return 1;
}

static int local_argument(const char *arg) {
    return *arg == '.' || strchr(arg, '/') || strchr(arg, '\\') ||
           (*arg && arg[1] == ':') || wpk_kind(arg) == WPK_DIR;
}

static int command(const char *text, WpkCommand *out) {
    static const char *const names[] = {"install", "upgrade", "downgrade", "uninstall", "list", "doctor", "gc", "store", "clean"};
    static const WpkCommand commands[] = {WPK_INSTALL_SPEC, WPK_UPGRADE, WPK_DOWNGRADE, WPK_UNINSTALL,
                                         WPK_LIST, WPK_DOCTOR, WPK_GC, WPK_STORE_INIT, WPK_CLEAN};
    for (size_t i = 0; i < sizeof commands / sizeof *commands; ++i)
        if (!strcmp(text, names[i])) { *out = commands[i]; return 1; }
    return 0;
}

static int registry_cli(const WpkEnvironment *env, const char *verb, const char *const *args, int count,
                        const char *registry, int confirmed, int offline, int dry_run) {
    WpkRegistryCommand operation;
    const char *id = registry, *url = NULL, *key = NULL, *floor = NULL, *query = NULL;
    if (!strcmp(verb, "registry")) {
        if (count == 1 && !strcmp(args[0], "list")) operation = WPK_REG_LIST;
        else if (count == 5 && !strcmp(args[0], "add")) {
            operation = WPK_REG_ADD; id = args[1]; url = args[2]; key = args[3]; floor = args[4];
        } else if (count == 4 && !strcmp(args[0], "rotate") && confirmed) {
            operation = WPK_REG_ROTATE; id = args[1]; key = args[2]; floor = args[3];
        } else if (count == 2 && (!strcmp(args[0], "disable") || !strcmp(args[0], "enable"))) {
            operation = !strcmp(args[0], "disable") ? WPK_REG_DISABLE : WPK_REG_ENABLE;
            id = args[1];
        } else return fail("Expected registry list, add, enable, disable or explicitly confirmed rotate");
        if (registry) return fail("Registry configuration takes a positional registry ID");
    } else if (!strcmp(verb, "sync")) {
        operation = WPK_REG_SYNC;
        if (count == 1 && !id) id = args[0];
        else if (count) return fail("Expected one registry ID for sync");
    } else {
        operation = !strcmp(verb, "search") ? WPK_REG_SEARCH : WPK_REG_INFO;
        if (count != 1) return fail("Expected one package name or search query");
        query = args[0];
    }
    if (confirmed && operation != WPK_REG_ROTATE) return fail("Key rotation confirmation applies only to registry rotate");
    if (operation != WPK_REG_LIST && (!id || !wpk_package_name(id)))
        return fail("Select a configured registry with --registry ID");
    WpkError error = {0};
    return wpk_registry_cli(env, operation, id, url, key, floor, query, offline, dry_run, &error) == WPK_OK ? 0 : fail(error.text);
}

static int cli(int argc, char **argv) {
    if (argc >= 3 && !strcmp(argv[1], "lock") && !strcmp(argv[2], "combine")) {
        if (argc < 6 || argc > 11) return fail("Expected a new file and two to seven native locks");
        WpkError error = {0};
        FILE *file = wpk_open_new(argv[3]);
        if (!file) return fail("Cannot create a new combined lock");
        int ok = wpk_combine(file, argc - 4, argv + 4, &error) == WPK_OK && wpk_flush(file);
        if (fclose(file)) ok = 0;
        if (!ok) {
            wpk_remove(argv[3], 0);
            return fail(*error.text ? error.text : "Cannot write combined lock");
        }
        return 0;
    }
    if (argc >= 3 && !strcmp(argv[1], "registry") &&
        (!strcmp(argv[2], "official") || !strcmp(argv[2], "check"))) {
        WpkError error = {0};
        if (argc == 4 && !strcmp(argv[2], "check"))
            return wpk_check_index(argv[3], &error) == WPK_OK ? 0 : fail(error.text);
        if (argc != 3 || strcmp(argv[2], "official")) return fail("Expected registry official or registry check INDEX");
        WpkEnvironment env;
        char cwd[WPK_PATH];
        if (wpk_fullpath(".", cwd, &error) != WPK_OK ||
            wpk_environment(&env, cwd, WPK_DEFAULT, NULL, &error) != WPK_OK) return fail(error.text);
        return wpk_official(&env, &error) == WPK_OK ? 0 : fail(error.text);
    }
    if (argc>=2 && !strcmp(argv[1],"ffi")) return wpk_generate_cli(argc,argv);
    if (argc >= 2 && !strcmp(argv[1], "publish")) {
        WpkError error = {0};
        if (argc != 4) return fail("Expected publish ARCHIVE HTTPS-URL");
        return wpk_publish_preview(argv[2], argv[3], &error) == WPK_OK ? 0 : fail(error.text);
    }
    if (argc == 1 || (argc == 2 && (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help")))) {
        print_help("wndpkg");
        return argc == 1;
    }
    if (argc == 2 && (!strcmp(argv[1], "-v") || !strcmp(argv[1], "--version"))) {
        puts("wndpkg (Wind " WIND_VERSION ")");
        return 0;
    }
    const char *store = NULL, *file = NULL, *registry = NULL, *registry_verb = NULL;
    const char *operands[5];
    int count = 0;
    WpkScope scope = WPK_DEFAULT;
    WpkCommand action = WPK_INSTALL_SPEC;
    int options = 1, has_command = 0, dry_run = 0, recover = 0, offline = 0, confirmed = 0;
    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (options && !strcmp(arg, "--")) { options = 0; continue; }
        if (options && (!strcmp(arg, "-h") || !strcmp(arg, "--help"))) { print_help("wndpkg"); return 0; }
        if (options && !strcmp(arg, "--offline")) { offline = 1; continue; }
        if (options && !strcmp(arg, "--confirm-key-rotation")) { confirmed = 1; continue; }
        if (options && !strcmp(arg, "--registry")) {
            if (registry || ++i == argc || !wpk_package_name(argv[i])) return fail("Expected one registry ID after --registry");
            registry = argv[i];
            continue;
        }
        if (options && !strcmp(arg, "--dry-run")) { dry_run = 1; continue; }
        if (options && !strcmp(arg, "--recover")) { recover = 1; continue; }
        if (options && !strcmp(arg, "-f")) {
            if (file || ++i == argc || !*argv[i]) return fail("Expected one requirements file after -f");
            file = argv[i];
            continue;
        }
        if (options && (!strcmp(arg, "--local") || !strcmp(arg, "--global"))) {
            if (scope != WPK_DEFAULT) return fail("Select only one of --local and --global");
            scope = !strcmp(arg, "--local") ? WPK_LOCAL : WPK_GLOBAL;
            continue;
        }
        if (options && !strcmp(arg, "--path")) {
            if (store || ++i == argc || !*argv[i]) return fail("Expected one directory after --path");
            store = argv[i];
            continue;
        }
        if (options && arg[0] == '-') return fail("Unknown or unavailable install option");
        if (!has_command) {
            if (!strcmp(arg, "registry") || !strcmp(arg, "sync") || !strcmp(arg, "search") || !strcmp(arg, "info"))
                registry_verb = arg;
            else if (!command(arg, &action)) return fail("Unknown or unavailable command");
            has_command = 1;
            continue;
        }
        if (!*arg || count == (int)(sizeof operands / sizeof *operands)) return fail("Unexpected command argument");
        operands[count++] = arg;
    }
    if (!has_command) return fail("Expected a command");
    WpkError error = {0};
    WpkEnvironment env;
    WpkStatus status = wpk_environment(&env, ".", scope, store, &error);
    if (status == WPK_MISSING) return fail("Cannot locate the user configuration directory");
    if (status != WPK_OK) return fail(error.text);
    if (registry_verb) {
        if (file || recover) return fail("Unexpected registry option");
        return registry_cli(&env, registry_verb, operands, count, registry, confirmed, offline, dry_run);
    }
    if (confirmed) return fail("Key rotation confirmation applies only to registry rotate");
    if (count > 2) return fail("Unexpected command argument");
    const char *argument = count ? operands[0] : NULL, *second = count == 2 ? operands[1] : NULL;
    if (second && !(action == WPK_STORE_INIT && !strcmp(argument, "unregister")))
        return fail("Unexpected command argument");
    if (file) {
        if (action != WPK_INSTALL_SPEC || argument) return fail("-f requires install and no other operand");
        action = WPK_INSTALL_FILE;
        argument = file;
    } else if (action == WPK_INSTALL_SPEC && argument) {
        if (!strncmp(argument, "https://", 8)) action = WPK_INSTALL_GIT;
        else if (local_argument(argument)) action = WPK_INSTALL_PATH;
    }
    if (action == WPK_STORE_INIT) {
        if (!argument || (strcmp(argument, "init") && strcmp(argument, "register") && strcmp(argument, "unregister")))
            return fail("Expected store init, store register or store unregister");
        if (!strcmp(argument, "register")) action = WPK_STORE_REGISTER;
        if (!strcmp(argument, "unregister")) action = WPK_STORE_UNREGISTER;
        argument = second;
    }
    if (!argument && (action == WPK_INSTALL_SPEC || action == WPK_DOWNGRADE || action == WPK_UNINSTALL))
        return fail("Expected a package request");
    if (argument && (action == WPK_LIST || action == WPK_DOCTOR || action == WPK_GC || action == WPK_CLEAN))
        return fail("This command takes no operand");
    if (recover) {
        if (action != WPK_DOCTOR) return fail("--recover requires doctor");
        action = WPK_RECOVER;
    }
    if (action == WPK_UNINSTALL && !wpk_package_name(argument)) return fail("Expected an installed package name");
    if (registry && (action != WPK_INSTALL_SPEC && action != WPK_UPGRADE && action != WPK_DOWNGRADE))
        return fail("--registry requires a registry package request");
    if (registry && !argument) return fail("--registry requires a named package");
    if (wpk_manage(&env, action, argument, registry, offline, dry_run, &error) != WPK_OK) return fail(error.text);
    return 0;
}

#ifdef _WIN32
int wmain(int argc, wchar_t **wide) {
    char **argv = calloc((size_t)argc + 1, sizeof *argv);
    if (!argv) return fail("Cannot allocate command line");
    int i = 0;
    while (i < argc && (argv[i] = wind_path_utf8(wide[i]))) ++i;
    int result = i == argc ? cli(argc, argv) : fail("Invalid Unicode command line");
    while (i) free(argv[--i]);
    free(argv);
    return result;
}
#else
int main(int argc, char **argv) { return cli(argc, argv); }
#endif
