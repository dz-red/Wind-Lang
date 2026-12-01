// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_TARGETCHECK_H
#define WIND_TARGETCHECK_H

#include "target/target.h"

int wind_check_freestanding_unit(const Program *program, const WindSource *source,
                                WindDiagnostics *diags, int imported);
int wind_check_freestanding_types(Program *program, WindDiagnostics *diags, const WindTargetSpec *profile);

#endif
