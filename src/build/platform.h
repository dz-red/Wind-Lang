// SPDX-License-Identifier: GPL-3.0-only
#ifndef WIND_PLATFORM_H
#define WIND_PLATFORM_H

#include <stdio.h>

#define WIND_PATH_CAP 4096

int wind_executable_path(char out[WIND_PATH_CAP]);
int wind_runtime_path(char out[WIND_PATH_CAP]);
#ifdef _WIN64
int wind_ucrt_compiler(const char *compiler);
#endif
int wind_spawn(char *const args[], FILE *log, int c_locale);
int wind_spawn_env(char *const args[], FILE *output, const char *directory, char *const env[]);
FILE *wind_temp_stream(void);
int wind_scratch_dir(char out[WIND_PATH_CAP]);
void wind_scratch_clean(const char *dir, const char *source, const char *app);

#endif
