// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_FREESTANDING_H
#define WIND_FREESTANDING_H

#include "target/target.h"

int wind_emit_freestanding_c(FILE *out, const Program *program, const WindTargetSpec *profile);

#endif
