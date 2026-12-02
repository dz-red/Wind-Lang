// SPDX-License-Identifier: GPL-3.0-only

#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ast/ast.h"

#ifndef WIND_RUNTIME_DIR
#define WIND_RUNTIME_DIR "runtime"
#endif

enum { MAX_BUILD_LINKS = WIND_MAX_LINKS + WIND_MAX_C_IMPORTS, LINK_FLAG_SIZE = 256 };

static int build_links(const Program *p, const char **links) {
    int n = p->nlinks;
    for (int i = 0; i < n; i++) links[i] = p->links[i];
    for (int i = 0; i < p->nc_imports; i++) {
        const char *library = p->c_imports[i].binding->library;
        if (!strcmp(library, "m") || ast_has_link(p, library)) continue;
        int j = p->nlinks;
        while (j < n && strcmp(links[j], library)) j++;
        if (j == n) links[n++] = library;
    }
    return n;
}

static int format_link(const char *name, char *flag) {
    size_t length = strlen(name);
    if (length >= 2 && name[0] == '"' && name[length - 1] == '"') {
        name++;
        length -= 2;
    }
    if (!length || length > LINK_FLAG_SIZE - 3 ||
        strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.+-:") < length) {
        fputs("[wind] invalid library name\n", stderr);
        return 0;
    }
    snprintf(flag, LINK_FLAG_SIZE, "-l%.*s", (int)length, name);
    return 1;
}

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

static const char *binding_runtime(const Program *program, int index) {
    const char *source = program->c_imports[index].binding->runtime_source;
    if (!source) return NULL;
    for (int i = 0; i < index; i++) {
        const char *previous = program->c_imports[i].binding->runtime_source;
        if (previous && !strcmp(source, previous)) return NULL;
    }
    return source;
}

#ifndef _WIN32
#include <errno.h>
#include <sys/wait.h>
#include <unistd.h>

static int build_program(const Program *program, const char *cc, int gc_strings, int nlinks,
                         const char *const *links, FILE *log) {
    char *wgc[] = {
        "gcc", "-O2", "-Werror=int-conversion", "-Werror=incompatible-pointer-types",
        "-Werror=return-type", "-iquote", WIND_RUNTIME_DIR, "-o", "app", "output_ast.c",
        WIND_RUNTIME_DIR "/gc.c", WIND_RUNTIME_DIR "/strings_gc.c",
        WIND_RUNTIME_DIR "/collections_gc.c", WIND_RUNTIME_DIR "/hosted.c",
        WIND_RUNTIME_DIR "/hosted_control.c", WIND_RUNTIME_DIR "/hosted_http.c", WIND_RUNTIME_DIR "/hosted_json.c", "-lm", NULL
    };
    char *boehm[] = {"gcc", "-O2", "-DWIND_USE_BOEHM", "-iquote", WIND_RUNTIME_DIR,
                    "-o", "app", "output_ast.c", WIND_RUNTIME_DIR "/hosted.c",
                    WIND_RUNTIME_DIR "/collections_gc.c", WIND_RUNTIME_DIR "/hosted_control.c",
                    WIND_RUNTIME_DIR "/hosted_http.c", WIND_RUNTIME_DIR "/hosted_json.c", "-lgc", "-lm", NULL};
    char **base = gc_strings ? wgc : boehm;
    char *args[sizeof wgc / sizeof *wgc + MAX_BUILD_LINKS + WIND_MAX_C_IMPORTS + 2];
    char flags[MAX_BUILD_LINKS][LINK_FLAG_SIZE];
    char runtime[WIND_MAX_C_IMPORTS][sizeof WIND_RUNTIME_DIR + 64];
    size_t argc = 0;
    while (base[argc]) { args[argc] = base[argc]; argc++; }
    args[0] = (char *)cc;
    for (int i = 0; i < program->nc_imports; i++) {
        const char *source = binding_runtime(program, i);
        if (!source) continue;
        int written = snprintf(runtime[i], sizeof runtime[i], "%s/%s", WIND_RUNTIME_DIR, source);
        if (written < 0 || (size_t)written >= sizeof runtime[i]) return 0;
        args[argc++] = runtime[i];
    }
    for (int i = 0; i < nlinks; i++) {
        if (!format_link(links[i], flags[i])) return 0;
        args[argc++] = flags[i];
    }
    args[argc] = NULL;
    pid_t child = fork();
    if (child < 0) { perror("fork"); return 0; }
    if (child == 0) {
        if (log && dup2(fileno(log), STDERR_FILENO) < 0) _exit(127);
        if (setenv("LC_ALL", "C", 1) != 0) {
            fputs("[wind] cannot set the locale for the C compiler\n", stderr);
            _exit(127);
        }
        execvp(args[0], args);
        perror(cc);
        _exit(127);
    }
    int status;
    while (waitpid(child, &status, 0) < 0) {
        if (errno == EINTR) continue;
        perror("waitpid");
        return 0;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
#else
static int build_program(const Program *program, const char *cc, int gc_strings, int nlinks,
                         const char *const *links, FILE *log) {
    (void)gc_strings;
    (void)cc;
    char cmd[1024] = "set \"LC_ALL=C\" && gcc -O2 -DGC_NOT_DLL -DWIND_USE_BOEHM -o app output_ast.c "
                     "-iquote \"" WIND_RUNTIME_DIR "\" \"" WIND_RUNTIME_DIR "/hosted.c\" "
                     "\"" WIND_RUNTIME_DIR "/collections_gc.c\" \"" WIND_RUNTIME_DIR "/hosted_control.c\" "
                     "\"" WIND_RUNTIME_DIR "/hosted_http.c\" \"" WIND_RUNTIME_DIR "/hosted_json.c\" -static -lgc -lm -lws2_32";
    for (int i = 0; i < program->nc_imports; i++) {
        const char *source = binding_runtime(program, i);
        if (!source) continue;
        size_t used = strlen(cmd);
        int written = snprintf(cmd + used, sizeof(cmd) - used, " -iquote \"%s\" \"%s/%s\"",
                               WIND_RUNTIME_DIR, WIND_RUNTIME_DIR, source);
        if (written < 0 || (size_t)written >= sizeof(cmd) - used) return 0;
    }
    for (int i = 0; i < nlinks; i++) {
        char flag[LINK_FLAG_SIZE];
        if (!format_link(links[i], flag)) return 0;
        size_t used = strlen(cmd);
        int written = snprintf(cmd + used, sizeof(cmd) - used, " %s", flag);
        if (written < 0 || (size_t)written >= sizeof(cmd) - used) return 0;
    }
    int saved = -1;
    if (log) {
        fflush(stderr);
        saved = _dup(_fileno(stderr));
        if (saved < 0) return 0;
        if (_dup2(_fileno(log), _fileno(stderr)) < 0) { _close(saved); return 0; }
    }
    int status = system(cmd);
    if (saved >= 0) { _dup2(saved, _fileno(stderr)); _close(saved); }
    return status == 0;
}
#endif

#include "diagnostics/errors.h"
#include "lexer/lexer.h"
#include "parser/astparse.h"
#include "codegen/astcodegen.h"
#include "modules/modules.h"
#include "target/target.h"
#include "sema/targetcheck.h"
#include "sema/hostedcheck.h"
#include "codegen/freestanding.h"
#include "build/objectbuild.h"

static int report_c_build_error(const Program *p, WindDiagnostics *diags, FILE *log) {
    char line[4096];
    while (fgets(line, sizeof line, log)) {
        int i = -1, fn = -1;
        WindDiagCode code;
        if (strstr(line, ": fatal error: ") &&
            (strstr(line, "No such file or directory") || strstr(line, "file not found")) &&
            sscanf(line, "wind-ffi-header-%d:", &i) == 1) {
            code = WD_C_HEADER;
        } else if (strstr(line, ": error: ") &&
                   sscanf(line, "wind-ffi-signature-%d-%d:", &i, &fn) == 2) {
            code = WD_C_SIGNATURE;
        } else {
            const char *needle = "cannot find -l";
            const char *lib = strstr(line, needle);
            if (!lib) { needle = "unable to find library -l"; lib = strstr(line, needle); }
            if (!lib) continue;
            lib += strlen(needle);
            size_t len = strcspn(lib, " \t\r\n:");
            for (i = 0; i < p->nc_imports; i++) {
                const char *name = p->c_imports[i].binding->library;
                if (strlen(name) == len && !strncmp(name, lib, len)) break;
            }
            code = WD_C_LIBRARY;
        }
        if (i < 0 || i >= p->nc_imports) continue;
        const CImport *import = &p->c_imports[i];
        const WindCModule *m = import->binding;
        WindRange range = import->range;
        char message[512];
        if (code == WD_C_HEADER) {
            snprintf(message, sizeof message, "C header `%s` not found", m->header);
            if (m->source) range = m->header_range;
        } else if (code == WD_C_LIBRARY) {
            snprintf(message, sizeof message, "C library `%s` not found by the linker", m->library);
            if (m->source) range = m->library_range;
        } else {
            int j = 0;
            while (j < fn && m->functions[j].name) j++;
            if (fn < 0 || j != fn || !m->functions[j].name) continue;
            snprintf(message, sizeof message, "C signature for `%.180s` does not match binding `%.100s`",
                     m->functions[fn].symbol, m->name);
            if (m->source) range = m->functions[fn].range;
        }
        wind_diag_emit(diags, &(WindDiagnostic){
            .code = code, .source = m->source ? m->source : import->source,
            .primary = range, .message = message
        });
        return 1;
    }
    return 0;
}

static void print_help(const char *prog) {
    fprintf(stderr,
        "Wind — compiler for the Wind language (.wnd -> binary)\n"
        "\n"
        "Usage:\n"
        "  %s <file.wnd>       compile; produces ./app\n"
        "  %s -s <file.wnd>    compile AND run immediately\n"
        "  %s --ast <file.wnd> print the AST and exit\n"
        "  %s --check <file.wnd> check Wind code without running a C compiler\n"
        "  %s --check --stdin --diag-json <file.wnd> check an editor buffer with its real path\n"
        "  %s --diag=compact|normal|learn <file.wnd> choose diagnostics (default: normal)\n"
        "  %s --explain W2001  explain a diagnostic code\n"
        "  %s --hosted <file.wnd> select the hosted target (default)\n"
        "  %s --cc=<executable> <file.wnd> select the Hosted C compiler (default: gcc)\n"
        "  %s --freestanding --check <file.wnd> check types and ABI without running GCC\n"
        "  %s --freestanding --target=x86_64-elf --check <file.wnd> select the freestanding ABI profile\n"
        "  %s --freestanding --emit-c <file.wnd> write freestanding C to stdout\n"
        "  %s --freestanding [--cc=<gcc>] [-o <file.o>] <file.wnd> build and audit an ELF object on Linux\n"
        "  %s --wgc <file.wnd> use WGC (the default on Linux)\n"
        "  %s --boehm <file.wnd> use the legacy Boehm collector\n"
        "  %s --help           this help\n",
        prog, prog, prog, prog, prog, prog, prog, prog, prog, prog, prog, prog, prog, prog, prog, prog);
}

int main(int argc, char *argv[]) {
    int run_after = 0, mode_ast = 0, mode_check = 0, from_stdin = 0;
    int mode_emit_c = 0;
    int collector_requested = 0;
    const char *object_path = NULL, *compiler = NULL;
    int invalid_object_options = 0;
    WindTargetOptions target_options = {0};
    WindDiagnostics diags = {0};
    if (argc == 3 && !strcmp(argv[1], "--explain")) {
        if (wind_diag_explain(argv[2])) return 0;
        fprintf(stderr, "[wind] no explanation for %s\n", argv[2]);
        return 1;
    }
#ifdef _WIN32
    int gc_strings = 0;
#else
    int gc_strings = 1;
#endif
    const char *input = NULL;

    for (int i = 1; i < argc; i++) {
        if (wind_target_parse_option(&target_options, argv[i])) continue;
        if (strcmp(argv[i], "-s") == 0 || strcmp(argv[i], "--start") == 0) {
            run_after = 1;
        } else if (strcmp(argv[i], "--ast") == 0) {
            mode_ast = 1;
        } else if (strcmp(argv[i], "--check") == 0) {
            mode_check = 1;
        } else if (!strcmp(argv[i], "--emit-c")) {
            mode_emit_c = 1;
        } else if (!strcmp(argv[i], "-o")) {
            if (object_path || i + 1 == argc || !*argv[i + 1]) invalid_object_options = 1;
            if (i + 1 < argc) object_path = argv[++i];
        } else if (!strcmp(argv[i], "--cc") || !strncmp(argv[i], "--cc=", 5)) {
            const char *value = argv[i][4] == '=' ? argv[i] + 5 : i + 1 < argc ? argv[++i] : "";
            if (compiler || !*value || *value == '-') invalid_object_options = 1;
            compiler = value;
        } else if (strcmp(argv[i], "--stdin") == 0) {
            from_stdin = 1;
        } else if (strcmp(argv[i], "--diag-json") == 0) {
            diags.mode = DIAG_JSON;
        } else if (strncmp(argv[i], "--diag=", 7) == 0) {
            if (!wind_diag_mode(argv[i] + 7, &diags.mode)) {
                fprintf(stderr, "[wind] unknown diagnostic mode: %s (use compact, normal or learn)\n", argv[i] + 7);
                return 1;
            }
        } else if (strcmp(argv[i], "--errors-simple") == 0) {
            diags.mode = DIAG_SIMPLE;
        } else if (strcmp(argv[i], "--wgc") == 0 || strcmp(argv[i], "--gc-strings") == 0) {
            gc_strings = 1;
            collector_requested = 1;
        } else if (strcmp(argv[i], "--boehm") == 0) {
            gc_strings = 0;
            collector_requested = 1;
        } else if (strcmp(argv[i], "--build") == 0) {

        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_help(argv[0]);
            return 0;
        } else if (argv[i][0] == '-') {
            fprintf(stderr, C_RED "[ERROR]" C_RST " unknown flag: %s\n", argv[i]);
            print_help(argv[0]);
            return 1;
        } else if (!input) {
            input = argv[i];
        } else {
            fprintf(stderr, C_RED "[ERROR]" C_RST " extra argument: %s\n", argv[i]);
            print_help(argv[0]);
            return 1;
        }
    }

    if (invalid_object_options) {
        wind_diag_emit(&diags, &(WindDiagnostic){.code = WD_TARGET_PROFILE,
            .message = "`-o` and `--cc` each require one nonempty value and cannot be repeated"});
        return 1;
    }
    if (!input) { print_help(argv[0]); return 1; }
    if ((from_stdin || diags.mode == DIAG_JSON) && (!mode_check || mode_ast || run_after)) {
        fputs("[wind] --stdin and --diag-json are only available with --check\n", stderr);
        return 1;
    }
    current_file = input;

    Program prog = {0};
    HostedAnalysis *analysis = NULL;
#ifdef _WIN32
    if (from_stdin) _setmode(_fileno(stdin), _O_BINARY);
#endif
    WindSource *src = from_stdin ? wind_source_read(&diags, input, stdin) : wind_source_open(&diags, input);
    if (!src) {
        wind_diag_emit(&diags, &(WindDiagnostic){.code = WD_IO, .message = "cannot read source file"});
        goto failed;
    }
    int ntok = 0;
    Token *toks = wind_lex(src->text, &ntok);
    int ok = wind_parse(toks, ntok, &prog, &diags, src, target_options.mode);
    wind_tokens_free(toks, ntok);
    if (!ok) goto failed;

    WindBuildTarget target;
    if (!wind_target_resolve(&target_options, prog.target, src, &diags, &target)) goto failed;
    if (object_path &&
        (target.mode != WIND_TARGET_FREESTANDING || mode_ast || mode_check || mode_emit_c)) {
        wind_diag_emit(&diags, &(WindDiagnostic){.code = WD_TARGET_FEATURE, .source = src,
            .message = "`-o` is only available when building a freestanding object"});
        goto failed;
    }
    if (compiler && (mode_ast || mode_emit_c || (mode_check && target.mode == WIND_TARGET_FREESTANDING))) {
        wind_diag_emit(&diags, &(WindDiagnostic){.code = WD_TARGET_FEATURE, .source = src,
            .message = "`--cc` is not available in this mode"});
        goto failed;
    }
    if (mode_emit_c && (target.mode != WIND_TARGET_FREESTANDING || mode_ast || mode_check ||
                        run_after || collector_requested)) {
        wind_diag_emit(&diags, &(WindDiagnostic){
            .code = WD_TARGET_FEATURE, .source = src,
            .message = "`--emit-c` requires the freestanding target and cannot be combined with other build modes"
        });
        goto failed;
    }
    if (target.mode == WIND_TARGET_FREESTANDING) {
        if (collector_requested || run_after) {
            const char *message = run_after ? "`--start` is not available for the freestanding target" :
                                             "garbage collector flags require the hosted target";
            wind_diag_emit(&diags, &(WindDiagnostic){
                .code = WD_TARGET_FEATURE, .source = src, .primary = prog.target.range, .message = message
            });
            goto failed;
        }
        if (mode_ast) {
            printf("Target profile: %s (%s)\n", target.profile->name, target.profile->abi);
            ast_dump_program(&prog, stdout);
            goto done;
        }
        if (!wind_check_freestanding_unit(&prog, src, &diags, 0) ||
            !wind_load_modules(&prog, src, &diags, target.mode) ||
            !wind_check_freestanding_types(&prog, &diags, target.profile))
            goto failed;
        if (mode_check) goto done;
        if (mode_emit_c) {
            if (!wind_emit_freestanding_c(stdout, &prog, target.profile)) {
                wind_diag_emit(&diags, &(WindDiagnostic){
                    .code = WD_IO, .source = src, .message = "cannot write freestanding C to stdout"
                });
                goto failed;
            }
        } else if (!wind_build_object(&prog, target.profile, compiler, object_path, src, &diags)) {
            goto failed;
        }
        goto done;
    }
#ifdef _WIN32
    if (compiler) {
        wind_diag_emit(&diags, &(WindDiagnostic){.code = WD_TARGET_FEATURE, .source = src,
            .message = "Hosted `--cc` is not available on Windows"});
        goto failed;
    }
    if (gc_strings) {
        wind_diag_emit(&diags, &(WindDiagnostic){
            .code = WD_TARGET_FEATURE, .source = src, .message = "`--wgc` is not available on Windows"
        });
        goto failed;
    }
#endif
    if (!wind_load_modules(&prog, src, &diags, target.mode) ||
        !ast_resolve_c_imports(&prog, src, &diags)) goto failed;

    if (mode_ast) {
        ast_dump_program(&prog, stdout);
        goto done;
    }

    analysis = wind_analyze_hosted(&prog, &diags, gc_strings);
    if (!analysis) goto failed;
    if (mode_check) goto done;

    FILE *o = tmpfile();
    if (!o) {
        wind_diag_emit(&diags, &(WindDiagnostic){.code = WD_IO, .message = "cannot open temporary file for generated code"});
        goto failed;
    }
    ok = wind_codegen(&prog, analysis, o, &diags, gc_strings);
    if (ok) {
        ok = fflush(o) == 0 && fseek(o, 0, SEEK_SET) == 0;
        FILE *generated = ok ? fopen("output_ast.c", "wb") : NULL;
        ok = generated != NULL;
        if (generated) {
            char buf[8192];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, o)) != 0) {
                if (fwrite(buf, 1, n, generated) != n) { ok = 0; break; }
            }
            if (fclose(generated) != 0 || ferror(o)) ok = 0;
        }
        if (!ok)
            wind_diag_emit(&diags, &(WindDiagnostic){.code = WD_IO, .message = "cannot write output_ast.c"});
    }
    fclose(o);
    if (!ok) goto failed;
    const char *links[MAX_BUILD_LINKS];
    int nlinks = build_links(&prog, links);
    FILE *gcc_log = prog.nc_imports ? tmpfile() : NULL;
    const char *cc = compiler ? compiler : "gcc";
    int built = build_program(&prog, cc, gc_strings, nlinks, links, gcc_log);
    if (gcc_log) {
        rewind(gcc_log);
        int reported = !built && report_c_build_error(&prog, &diags, gcc_log);
        if (!reported) {
            rewind(gcc_log);
            char line[4096];
            while (fgets(line, sizeof line, gcc_log)) fputs(line, stderr);
        }
        fclose(gcc_log);
        if (reported) goto failed;
    }
    if (!built) goto gcc_failed;
    if (diags.mode != DIAG_COMPACT && diags.mode != DIAG_SIMPLE)
        fprintf(stderr, C_CYN "Done: ./app" C_RST "\n");
    if (run_after) {
#ifdef _WIN32
        int r = system(".\\app");
#else
        int r = system("./app");
#endif
        (void)r;
    }
done:
    hosted_analysis_destroy(analysis);
    ast_free_program(&prog);
    wind_diag_free(&diags);
    return 0;

gcc_failed:
    wind_diag_emit(&diags, &(WindDiagnostic){.code = WD_GCC, .message = "C compiler could not build the generated C code"});
failed:
    hosted_analysis_destroy(analysis);
    wind_diag_summary(&diags);
    ast_free_program(&prog);
    wind_diag_free(&diags);
    return 1;
}
