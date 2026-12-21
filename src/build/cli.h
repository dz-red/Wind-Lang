// SPDX-License-Identifier: GPL-3.0-only
#ifndef WIND_CLI_H
#define WIND_CLI_H

#include "target/target.h"

typedef enum { CLI_LEGACY, CLI_BUILD, CLI_RUN, CLI_CHECK, CLI_AST, CLI_TEST } WindCommand;

typedef struct {
    WindCommand command;
    int run_after, mode_ast, mode_check, mode_emit_c, from_stdin;
    int gc_strings, collector_requested;
    int memcheck, memcheck_json, memcheck_strict, memcheck_report_options;
    const char *memcheck_output;
    const char *input, *object_path, *compiler;
    int program_argc;
    char **program_argv;
    WindTargetOptions target;
    WindDiagnostics diags;
} WindCli;

int wind_cli_parse(int argc, char **argv, WindCli *cli);
int wind_cli_test(void);

#endif
