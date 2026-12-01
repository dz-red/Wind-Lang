// SPDX-License-Identifier: GPL-3.0-only

#include <string.h>

#include "target/target.h"

enum { ELF_MACHINE_AMD64 = 62, ELF_CLASS_64 = 2, ELF_DATA_LSB = 1 };

static const WindTargetSpec x86_64_elf = {
    .name = "x86_64-elf", .abi = "System V AMD64",
    .byte_bits = 8, .int_bits = 32, .pointer_bits = 64,
    .elf_machine = ELF_MACHINE_AMD64, .elf_class = ELF_CLASS_64, .elf_data = ELF_DATA_LSB,
    .max_static_bytes = INT32_MAX
};

static const WindTargetSpec *default_profile(void) {
#if defined(__linux__) && defined(__x86_64__) && !defined(__ILP32__)
    return &x86_64_elf;
#else
    return NULL;
#endif
}

int wind_target_parse_option(WindTargetOptions *options, const char *arg) {
    WindTargetMode mode;
    if (!strcmp(arg, "--hosted")) mode = WIND_TARGET_HOSTED;
    else if (!strcmp(arg, "--freestanding")) mode = WIND_TARGET_FREESTANDING;
    else if (!strncmp(arg, "--target=", 9)) {
        const char *profile = arg + 9;
        if (options->profile && strcmp(options->profile, profile)) options->conflicting_profiles = 1;
        options->profile = profile;
        return 1;
    } else return 0;

    if (options->mode != WIND_TARGET_UNSPECIFIED && options->mode != mode)
        options->conflicting_modes = 1;
    options->mode = mode;
    return 1;
}

static int target_error(WindDiagnostics *diags, WindDiagCode code, const WindSource *source,
                        WindRange range, const char *message, const char *suggestions) {
    wind_diag_emit(diags, &(WindDiagnostic){
        .code = code, .source = source, .primary = range, .message = message, .suggestions = suggestions
    });
    return 0;
}

int wind_target_resolve(const WindTargetOptions *options, WindTargetDecl declaration,
                        const WindSource *source, WindDiagnostics *diags, WindBuildTarget *out) {
    WindRange cli = {0};
    if (options->conflicting_modes)
        return target_error(diags, WD_TARGET_MODE, source, cli,
                            "`--hosted` and `--freestanding` cannot be used together", NULL);
    if (declaration.mode != WIND_TARGET_UNSPECIFIED && options->mode != WIND_TARGET_UNSPECIFIED &&
        declaration.mode != options->mode)
        return target_error(diags, WD_TARGET_MODE, source, declaration.range,
                            "source target conflicts with the command-line target",
                            "Remove the target flag or make it match the source directive.");

    WindTargetMode mode = declaration.mode != WIND_TARGET_UNSPECIFIED ? declaration.mode : options->mode;
    *out = (WindBuildTarget){.mode = mode == WIND_TARGET_UNSPECIFIED ? WIND_TARGET_HOSTED : mode};
    if (options->conflicting_profiles)
        return target_error(diags, WD_TARGET_PROFILE, source, cli, "conflicting `--target` profiles", NULL);
    if (out->mode == WIND_TARGET_HOSTED) {
        if (!options->profile) return 1;
        return target_error(diags, WD_TARGET_PROFILE, source, cli, "`--target` requires the freestanding target",
                            "Select the environment with `--freestanding` or `target freestanding`.");
    }

    if (options->profile) {
        if (!*options->profile)
            return target_error(diags, WD_TARGET_PROFILE, source, cli, "`--target` requires a nonempty profile name",
                                "Use `--target=x86_64-elf`.");
        if (strcmp(options->profile, x86_64_elf.name)) {
            char message[256];
            snprintf(message, sizeof message, "unknown freestanding target profile `%.120s`", options->profile);
            return target_error(diags, WD_TARGET_PROFILE, source, cli, message, "Use `--target=x86_64-elf`.");
        }
        out->profile = &x86_64_elf;
    } else {
        out->profile = default_profile();
        if (!out->profile)
            return target_error(diags, WD_TARGET_PROFILE, source, declaration.range,
                                "there is no default freestanding target profile for this host",
                                "Select `--target=x86_64-elf` explicitly.");
    }
    return 1;
}
