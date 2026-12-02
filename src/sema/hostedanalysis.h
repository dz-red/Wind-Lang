// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_HOSTEDANALYSIS_H
#define WIND_HOSTEDANALYSIS_H

#include "sema/hostedcheck.h"

typedef enum {
    HA_DECLARATION, HA_ASSIGNMENT, HA_ARRAY_SIZE, HA_CONVERSION, HA_BINDING, HA_FUNCTION,
    HA_BINARY, HA_UNARY, HA_TRY
} HostedFact;

HostedAnalysis *hosted_analysis_create(const Program *program);
void hosted_analysis_record(HostedAnalysis *analysis, HostedFact kind, const void *site,
                            const void *value, size_t size);

#endif
