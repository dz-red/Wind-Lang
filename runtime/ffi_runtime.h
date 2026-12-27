// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.

#ifndef WIND_FFI_RUNTIME_H
#define WIND_FFI_RUNTIME_H

#include <stdint.h>

typedef struct { uint64_t id; } WindFfiHandle;

WindFfiHandle wind_ffi_open(void *ptr, unsigned type, const char *operation);
_Noreturn void wind_ffi_out_failed(int status, const char *operation);
void *wind_ffi_pin(WindFfiHandle handle, unsigned type, const char *operation);
void wind_ffi_unpin(WindFfiHandle handle);
void wind_ffi_unpin_guard(void *context);
void *wind_ffi_take(WindFfiHandle handle, unsigned type, const char *operation);
void wind_ffi_escrow(WindFfiHandle handle, unsigned type);
void wind_ffi_claim_for_drop(WindFfiHandle handle, unsigned type);
void wind_ffi_accept(WindFfiHandle handle, unsigned type);
void wind_ffi_retire(WindFfiHandle handle);

typedef struct WindFfiSubscription {
    struct WindFfiSubscription **target;
    unsigned calls;
    enum { WIND_SUB_IDLE, WIND_SUB_STARTING, WIND_SUB_ACTIVE, WIND_SUB_STOPPING } phase;
} WindFfiSubscription;

void wind_ffi_subscribe(WindFfiSubscription *sub, WindFfiSubscription **target, const char *operation);
void wind_ffi_subscribed(WindFfiSubscription *sub);
void wind_ffi_unsubscribe(WindFfiSubscription *sub, const char *operation);
void wind_ffi_unsubscribed(WindFfiSubscription *sub);
void wind_ffi_callback_enter(WindFfiSubscription *sub);
void wind_ffi_callback_leave(WindFfiSubscription *sub);

#endif
