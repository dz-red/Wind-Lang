// SPDX-License-Identifier: GPL-3.0-only

#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ast/ast.h"
#include "build/cli.h"
#include "build/platform.h"
#include "wind_path.h"
#include "wndpkg/package.h"

enum { MAX_BUILD_LINKS = WIND_MAX_LINKS + WIND_MAX_C_IMPORTS, LINK_FLAG_SIZE = 256 };

static int build_links(const Program *p, const char **links) {
    int n = p->nlinks;
    for (int i = 0; i < n; i++) links[i] = p->links[i];
    for (int i = 0; i < p->nc_imports; i++) {
        if (p->c_imports[i].binding->package_archive) continue;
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

static int native_compiler_matches(const char *cc) {
    const char *expected = wpk_native_target();
    if (!expected) return 0;
    FILE *out = wind_temp_stream();
    if (!out) return 0;
    char *args[] = {(char *)cc, "-dumpmachine", NULL};
    char actual[128];
    int ok = wind_spawn_env(args, out, NULL, NULL) == 0 &&
             fseek(out, 0, SEEK_SET) == 0 && fgets(actual, sizeof actual, out);
    fclose(out);
    if (!ok) return 0;
    size_t end = strcspn(actual, "\r\n");
    if (!actual[end]) return 0;
    actual[end] = '\0';
    size_t arch = strcspn(expected, "-");
    const char *abi = strstr(actual, "-linux-");
    return !strncmp(actual, expected, arch + 1) && abi && !strcmp(abi, strstr(expected, "-linux-"));
}

static int build_program(const Program *program, const char *cc, int gc_strings, int nlinks,
                         const char *const *links, FILE *log, char *runtime_dir,
                         char *generated, char *output) {
    static const char *const sources[] = {"hosted.c", "collections_gc.c", "hosted_control.c",
                                         "hosted_http.c", "hosted_json.c", "gc.c", "strings_gc.c"};
    enum { SOURCE_COUNT = sizeof sources / sizeof *sources };
    char *args[32 + SOURCE_COUNT + MAX_BUILD_LINKS + 2 * WIND_MAX_C_IMPORTS];
    char flags[MAX_BUILD_LINKS][LINK_FLAG_SIZE];
    char *paths[WIND_MAX_C_IMPORTS + SOURCE_COUNT];
    size_t argc = 0, npaths = 0;
    int ok = 0;
    int native = 0;
    args[argc++] = (char *)cc;
    args[argc++] = "-O2";
    if (gc_strings) {
        args[argc++] = "-Werror=int-conversion";
        args[argc++] = "-Werror=incompatible-pointer-types";
        args[argc++] = "-Werror=return-type";
    } else args[argc++] = "-DWIND_USE_BOEHM";
    args[argc++] = "-iquote";
    args[argc++] = runtime_dir;
    args[argc++] = "-iquote";
    args[argc++] = ".";
    args[argc++] = "-o";
    args[argc++] = output;
    args[argc++] = generated;
    for (int i = 0; i < SOURCE_COUNT + program->nc_imports; i++) {
        if (!gc_strings && (i == SOURCE_COUNT - 1 || i == SOURCE_COUNT - 2)) continue;
        const char *source = i < SOURCE_COUNT ? sources[i] : binding_runtime(program, i - SOURCE_COUNT);
        if (!source) continue;
        size_t len = strlen(runtime_dir) + strlen(source) + 2;
        char *path = malloc(len);
        if (!path) goto done;
        snprintf(path, len, "%s/%s", runtime_dir, source);
        paths[npaths++] = path;
        args[argc++] = path;
    }
    /* Архивы идут перед системными библиотеками и зависимостями из postorder. */
    for (int i = program->nc_imports; i > 0; --i) {
        const char *archive = program->c_imports[i - 1].binding->package_archive;
        if (!archive) continue;
        if (!native && !native_compiler_matches(cc)) {
            fputs("[wind] C compiler target does not match the selected native archives\n", stderr);
            goto done;
        }
        native = 1;
        args[argc++] = (char *)archive;
    }
    if (!gc_strings) args[argc++] = "-lgc";
    args[argc++] = "-lm";
#ifdef _WIN32
    args[argc++] = "-lws2_32";
#endif
    for (int i = 0; i < nlinks; i++) {
        if (!format_link(links[i], flags[i])) goto done;
        args[argc++] = flags[i];
    }
    args[argc] = NULL;
    ok = wind_spawn(args, log, 1) == 0;
done:
    while (npaths) free(paths[--npaths]);
    return ok;
}

#include "diagnostics/errors.h"
#include "lexer/lexer.h"
#include "parser/astparse.h"
#include "codegen/astcodegen.h"
#include "modules/modules.h"
#include "target/target.h"
#include "sema/targetcheck.h"
#include "sema/definite.h"
#include "sema/nominal.h"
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

static int wind_main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "--internal-wndpkg-validate-v1"))
        return wind_validate_package(argv[2], argv[3], 1);
    if (argc == 4 && !strcmp(argv[1], "--internal-wndpkg-validate-sources-v2"))
        return wind_validate_package(argv[2], argv[3], 0);
    if (argc == 4 && !strcmp(argv[1], "--internal-wndpkg-validate-plan-v2"))
        return wind_validate_plan(argv[2], argv[3]);
    if (argc == 4 && !strcmp(argv[1], "--internal-wndpkg-binding-requirements-v3"))
        return wind_binding_requirements(argv[2], argv[3]);
    WindCli cli = {0};
    int result = wind_cli_parse(argc, argv, &cli);
    if (result >= 0) { wind_diag_free(&cli.diags); return result; }
    if (cli.command == CLI_TEST) return wind_cli_test();
    int run_after = cli.run_after, mode_ast = cli.mode_ast, mode_check = cli.mode_check;
    int mode_emit_c = cli.mode_emit_c, from_stdin = cli.from_stdin, gc_strings = cli.gc_strings;
    int collector_requested = cli.collector_requested;
    const char *input = cli.input, *object_path = cli.object_path, *compiler = cli.compiler;
    WindTargetOptions target_options = cli.target;
    WindDiagnostics diags = cli.diags;
    result = 0;
    current_file = input;

    Program prog = {0};
    WpkReader reader = {0};
    HostedAnalysis *analysis = NULL;
    char scratch[WIND_PATH_CAP];
    char generated_path[WIND_PATH_CAP + sizeof "/output_ast.c"] = "output_ast.c";
#ifdef _WIN32
    char app[WIND_PATH_CAP + sizeof "/app.exe"] = "./app.exe";
#else
    char app[WIND_PATH_CAP + sizeof "/app"] = "./app";
#endif
    int private_build = 0;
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
            const char *message = run_after ? "run is only available for the hosted target" :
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
            !wind_load_modules(&prog, src, &diags, target.mode, &reader) ||
            !wind_register_nominals(&prog, &diags, 0) ||
            !wind_check_freestanding_types(&prog, &diags, target.profile) ||
            !wind_check_definite(&prog, src, &diags, 1))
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
    if (gc_strings) {
        wind_diag_emit(&diags, &(WindDiagnostic){
            .code = WD_TARGET_FEATURE, .source = src, .message = "`--wgc` is not available on Windows"
        });
        goto failed;
    }
#endif
    if (!wind_load_modules(&prog, src, &diags, target.mode, &reader) ||
        !ast_resolve_c_imports(&prog, src, &diags)) goto failed;

    if (mode_ast) {
        ast_dump_program(&prog, stdout);
        goto done;
    }

    if (!wind_register_nominals(&prog, &diags, 1)) goto failed;
    analysis = wind_analyze_hosted(&prog, &diags, gc_strings);
    if (!analysis || !wind_check_definite(&prog, src, &diags, 0)) goto failed;
    if (mode_check) goto done;

    char runtime_dir[WIND_PATH_CAP];
    if (!wind_runtime_path(runtime_dir)) goto failed;
    if (cli.command == CLI_RUN) {
        if (!wind_scratch_dir(scratch)) {
            wind_diag_emit(&diags, &(WindDiagnostic){.code = WD_IO, .message = "cannot create a temporary build directory"});
            goto failed;
        }
        private_build = 1;
        snprintf(generated_path, sizeof generated_path, "%s/output_ast.c", scratch);
#ifdef _WIN32
        snprintf(app, sizeof app, "%s/app.exe", scratch);
#else
        snprintf(app, sizeof app, "%s/app", scratch);
#endif
    }
    FILE *o = wind_temp_stream();
    if (!o) {
        wind_diag_emit(&diags, &(WindDiagnostic){.code = WD_IO, .message = "cannot open temporary file for generated code"});
        goto failed;
    }
    ok = wind_codegen(&prog, analysis, o, &diags, gc_strings);
    if (ok) {
        ok = fflush(o) == 0 && fseek(o, 0, SEEK_SET) == 0;
        FILE *generated = ok ? wind_fopen(generated_path, "wb") : NULL;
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
    FILE *gcc_log = prog.nc_imports ? wind_temp_stream() : NULL;
    const char *cc = compiler ? compiler : "gcc";
    int built = build_program(&prog, cc, gc_strings, nlinks, links, gcc_log, runtime_dir, generated_path, app);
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
    if (!private_build && diags.mode != DIAG_COMPACT && diags.mode != DIAG_SIMPLE)
        fprintf(stderr, C_CYN "Done: %s" C_RST "\n", app);
    if (run_after) {
        wpk_reader_close(&reader);
        char **args = calloc((size_t)cli.program_argc + 2, sizeof *args);
        if (!args) goto failed;
        args[0] = app;
        for (int i = 0; i < cli.program_argc; i++) args[i + 1] = cli.program_argv[i];
        result = wind_spawn(args, NULL, 0);
        free(args);
    }
done:
    wpk_reader_close(&reader);
    if (private_build) wind_scratch_clean(scratch, generated_path, app);
    hosted_analysis_destroy(analysis);
    ast_free_program(&prog);
    wind_diag_free(&diags);
    return result;

gcc_failed:
    wind_diag_emit(&diags, &(WindDiagnostic){.code = WD_GCC, .message = "C compiler could not build the generated C code"});
failed:
    wpk_reader_close(&reader);
    if (private_build) wind_scratch_clean(scratch, generated_path, app);
    hosted_analysis_destroy(analysis);
    wind_diag_summary(&diags);
    ast_free_program(&prog);
    wind_diag_free(&diags);
    return 1;
}

#ifdef _WIN32
int wmain(int argc, wchar_t **wide_argv) {
    char **argv = calloc((size_t)argc + 1, sizeof *argv);
    if (!argv) return 1;
    int result = 1, n = 0;
    for (; n < argc; n++) {
        argv[n] = wind_path_utf8(wide_argv[n]);
        if (!argv[n]) break;
    }
    if (n == argc) result = wind_main(argc, argv);
    else fputs("[wind] cannot decode command line as UTF-8\n", stderr);
    while (n) free(argv[--n]);
    free(argv);
    return result;
}
#else
int main(int argc, char **argv) { return wind_main(argc, argv); }
#endif
