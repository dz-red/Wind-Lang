// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_ELFAUDIT_H
#define WIND_ELFAUDIT_H

#include "target/target.h"

#ifdef __linux__
WindDiagCode wind_audit_elf(const unsigned char *bytes, size_t length, const Program *program,
                           const WindTargetSpec *target, char *message, size_t capacity);
#endif

#endif
