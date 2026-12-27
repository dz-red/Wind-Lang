// SPDX-License-Identifier: GPL-3.0-only
#ifndef WIND_BUILD_RUNTIME_H
#define WIND_BUILD_RUNTIME_H

#include "build/platform.h"

typedef struct {
    char directory[WIND_PATH_CAP];
    char archive[WIND_PATH_CAP];
#ifdef _WIN64
    void *directory_handle, *archive_handle;
#endif
} WindHostedRuntime;

int wind_hosted_runtime_open(WindHostedRuntime *runtime, const char *sources,
                             const char *cc, int wgc, int memcheck, int threaded);
void wind_hosted_runtime_close(WindHostedRuntime *runtime);

#endif
