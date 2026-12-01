// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_OBJECTBUILD_H
#define WIND_OBJECTBUILD_H

#include "target/target.h"

int wind_build_object(const Program *program, const WindTargetSpec *profile,
                      const char *compiler, const char *output, const WindSource *source,
                      WindDiagnostics *diags);

#endif
