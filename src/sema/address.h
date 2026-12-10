// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIND_ADDRESS_H
#define WIND_ADDRESS_H

#include "ast/ast.h"

#define WIND_ADDRESS_SELF (UINT64_C(1) << 63)

typedef struct { uint64_t result, capture; } WindAddressEffects;
WindAddressEffects wind_address_call_effects(const Program *program, const WindCallPlan *plan);
void wind_summarize_addresses(Program *program, SymbolId last_symbol);

#endif
