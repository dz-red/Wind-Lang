// SPDX-License-Identifier: GPL-3.0-only
#include "build/cli.h"
#include "build/platform.h"
#include "wind_path.h"

#include <string.h>

static void print_help(FILE *out) {
    fputs(
        "Wind compiler\n\n"
        "Usage: wind <command> [options] <file.wnd>\n"
        "  build    Build ./app (app.exe on Windows), or a Freestanding object\n"
        "  run      Build and run Hosted code: wind run main.wnd -- [args...]\n"
        "  check    Check Wind code without generating C or running a C compiler\n"
        "  ast      Print the AST\n"
        "  test     Run the Hosted programs listed in ./Windtests\n\n"
        "Packages: prepare dependencies with wndpkg; wind reads the local lock offline.\n\n"
        "Options:\n"
        "  --hosted | --freestanding  Select execution environment\n"
        "  --target=x86_64-elf        Select the Freestanding ABI profile\n"
        "  --cc <executable>          Select the C compiler (default: gcc)\n"
        "  -o <file.o>                Set the Freestanding object path\n"
        "  --wgc | --boehm            Select the Hosted collector\n"
        "  --memcheck[=off|basic|standard|full]  Instrument Hosted/WGC or Freestanding builds\n"
        "  --memcheck-format=text|json  Select report format (default: text)\n"
        "  --memcheck-output=<file>    Write the report to a file (default: stderr)\n"
        "  --memcheck-strict[=error|warning]  Fail successful runs on findings\n"
        "  --stdin --diag-json        Editor-buffer input and JSONL diagnostics (check only)\n"
        "  --diag=compact|normal|learn  Select diagnostic style (default: normal)\n"
        "  --explain <code>           Explain a diagnostic\n"
        "  --version                  Print the compiler version\n"
        "  -h, --help                 Print this help\n\n"
        "Legacy forms: wind file.wnd, wind -s file.wnd, wind --check file.wnd,\n"
        "wind --ast file.wnd, wind --freestanding --emit-c file.wnd.\n", out);
}

static int usage_error(const char *message, const char *value) {
    if (value) fprintf(stderr, "[wind] %s: %s\n", message, value);
    else fprintf(stderr, "[wind] %s\n", message);
    fputs("See 'wind --help'.\n", stderr);
    return 1;
}

int wind_cli_parse(int argc, char **argv, WindCli *cli) {
    const char *commands[] = {"", "build", "run", "check", "ast", "test"};
    int start = 1, invalid_value = 0, mem_options = 0;
#ifndef _WIN32
    cli->gc_strings = 1;
#endif
    if (argc > 1) {
        for (int i = CLI_BUILD; i <= CLI_TEST; i++) {
            if (!strcmp(argv[1], commands[i])) { cli->command = i; start++; break; }
        }
    }
    if (argc == 1) { print_help(stderr); return 1; }
    if (argc == 2 && !strcmp(argv[1], "--version")) {
        puts("Wind " WIND_VERSION);
        return 0;
    }
    if (argc == start + 1 && (!strcmp(argv[start], "-h") || !strcmp(argv[start], "--help"))) {
        print_help(stdout);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "--explain")) {
        if (wind_diag_explain(argv[2])) return 0;
        return usage_error("no explanation for diagnostic", argv[2]);
    }
    if (cli->command == CLI_TEST)
        return argc == start ? -1 : usage_error("test takes no arguments; list programs in Windtests", NULL);

    for (int i = start; i < argc; i++) {
        const char *arg = argv[i];
        if (!strcmp(arg, "--")) {
            if (!(cli->command == CLI_RUN || cli->run_after) || !cli->input)
                return usage_error("'--' must follow the input file in run mode", NULL);
            cli->program_argc = argc - i - 1;
            cli->program_argv = argv + i + 1;
            break;
        }
        if (wind_target_parse_option(&cli->target, arg)) continue;
        if (!strcmp(arg, "-s") || !strcmp(arg, "--start")) cli->run_after = 1;
        else if (!strcmp(arg, "--ast")) cli->mode_ast = 1;
        else if (!strcmp(arg, "--check")) cli->mode_check = 1;
        else if (!strcmp(arg, "--emit-c")) cli->mode_emit_c = 1;
        else if (!strcmp(arg, "-o") || !strcmp(arg, "--cc") || !strncmp(arg, "--cc=", 5)) {
            const char **slot = !strcmp(arg, "-o") ? &cli->object_path : &cli->compiler;
            const char *value = !strncmp(arg, "--cc=", 5) ? arg + 5 :
                i + 1 < argc && argv[i + 1][0] != '-' ? argv[++i] : "";
            if (*slot || !*value || *value == '-') invalid_value = 1;
            *slot = value;
        } else if (!strcmp(arg, "--stdin")) cli->from_stdin = 1;
        else if (!strcmp(arg, "--diag-json")) cli->diags.mode = DIAG_JSON;
        else if (!strncmp(arg, "--diag=", 7)) {
            if (!wind_diag_mode(arg + 7, &cli->diags.mode))
                return usage_error("unknown diagnostic mode (use compact, normal or learn)", arg + 7);
        } else if (!strcmp(arg, "--errors-simple")) cli->diags.mode = DIAG_SIMPLE;
        else if (!strcmp(arg, "--wgc") || !strcmp(arg, "--gc-strings") || !strcmp(arg, "--boehm")) {
            int wgc = strcmp(arg, "--boehm") != 0;
            if (cli->collector_requested && cli->gc_strings != wgc)
                return usage_error("--wgc and --boehm cannot be combined", NULL);
            cli->collector_requested = 1;
            cli->gc_strings = wgc;
        } else if (!strcmp(arg, "--memcheck") || !strncmp(arg, "--memcheck=", 11)) {
            const char *level = arg[10] == '=' ? arg + 11 : "standard";
            if (!strcmp(level, "off")) cli->memcheck = 0;
            else if (!strcmp(level, "basic")) cli->memcheck = 1;
            else if (!strcmp(level, "standard")) cli->memcheck = 2;
            else if (!strcmp(level, "full")) cli->memcheck = 3;
            else return usage_error("unknown memcheck level", level);
            mem_options |= 1;
        } else if (!strncmp(arg, "--memcheck-format=", 18)) {
            const char *format = arg + 18;
            if (!strcmp(format, "json")) cli->memcheck_json = 1;
            else if (!strcmp(format, "text")) cli->memcheck_json = 0;
            else return usage_error("unknown memcheck format", format);
            mem_options |= 2;
        } else if (!strncmp(arg, "--memcheck-output=", 18)) {
            cli->memcheck_output = arg + 18;
            if (!*cli->memcheck_output) return usage_error("memcheck output path is empty", NULL);
            mem_options |= 2;
        } else if (!strcmp(arg, "--memcheck-strict") || !strncmp(arg, "--memcheck-strict=", 18)) {
            const char *level = arg[17] == '=' ? arg + 18 : "error";
            if (!strcmp(level, "error")) cli->memcheck_strict = 1;
            else if (!strcmp(level, "warning")) cli->memcheck_strict = 2;
            else return usage_error("unknown memcheck strict level", level);
            mem_options |= 2;
        } else if (!strcmp(arg, "--build") && cli->command == CLI_LEGACY) {
        } else if (arg[0] == '-') return usage_error("unknown flag", arg);
        else if (!cli->input) cli->input = arg;
        else return usage_error("unexpected argument", arg);
    }
    if (invalid_value) {
        wind_diag_emit(&cli->diags, &(WindDiagnostic){.code = WD_TARGET_PROFILE,
            .message = "`-o` and `--cc` each require one nonempty value and cannot be repeated"});
        return 1;
    }
    if (!cli->input) return usage_error("missing input file", NULL);
    if (cli->command == CLI_LEGACY && cli->input == argv[1] && !cli->from_stdin &&
        !strpbrk(cli->input, "./\\")) {
        FILE *f = wind_fopen(cli->input, "rb");
        if (!f) return usage_error("unknown command or input file", cli->input);
        fclose(f);
    }
    if (cli->command != CLI_LEGACY && (cli->run_after || cli->mode_ast || cli->mode_check || cli->mode_emit_c))
        return usage_error("do not combine a command with legacy mode flags", NULL);
    cli->run_after |= cli->command == CLI_RUN;
    cli->mode_ast |= cli->command == CLI_AST;
    cli->mode_check |= cli->command == CLI_CHECK;
    if (cli->run_after + cli->mode_ast + cli->mode_check + cli->mode_emit_c > 1)
        return usage_error("conflicting build modes", NULL);
    if ((cli->from_stdin || cli->diags.mode == DIAG_JSON) && !cli->mode_check)
        return usage_error("--stdin and --diag-json require check mode", NULL);
    if (mem_options && cli->command != CLI_BUILD && cli->command != CLI_RUN)
        return usage_error("memcheck options require 'wind build' or 'wind run'", NULL);
    if ((mem_options & 2) && !cli->memcheck)
        return usage_error("memcheck report options require an enabled --memcheck level", NULL);
    cli->memcheck_report_options = (mem_options & 2) != 0;
    return -1;
}

int wind_cli_test(void) {
    FILE *manifest = wind_fopen("Windtests", "rb");
    if (!manifest) return usage_error("cannot open Windtests in the current directory", NULL);
    char exe[WIND_PATH_CAP];
    if (!wind_executable_path(exe)) {
        fclose(manifest);
        return usage_error("cannot locate the Wind executable", NULL);
    }
    unsigned total = 0, failed = 0;
    char line[WIND_PATH_CAP];
    while (fgets(line, sizeof line, manifest)) {
        size_t len = strlen(line);
        if (len == sizeof line - 1 && line[len - 1] != '\n') {
            fclose(manifest);
            return usage_error("line too long in Windtests", NULL);
        }
        while (len && strchr("\r\n\t ", line[len - 1])) line[--len] = '\0';
        char *path = line + strspn(line, " \t");
        if (!*path || *path == '#') continue;
        if (*path == '-') {
            fclose(manifest);
            return usage_error("prefix a test path starting with '-' with './'", path);
        }
        fprintf(stderr, "[wind] test %s\n", path);
        char *args[] = {exe, "run", path, NULL};
        if (wind_spawn(args, NULL, 0) != 0) failed++;
        total++;
    }
    int err = ferror(manifest);
    fclose(manifest);
    if (err || !total) return usage_error(err ? "cannot read Windtests" : "no tests in Windtests", NULL);
    fprintf(stderr, "[wind] %u passed, %u failed\n", total - failed, failed);
    return failed != 0;
}
