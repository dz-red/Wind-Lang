// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.

#include "ffi_runtime.h"
#include "memcheck.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct {
    void *ptr;
    uintptr_t address;
    unsigned type, pins;
    int closing;
#ifdef WIND_THREADS
    int owner;
#endif
    uint32_t generation, next;
} Slot;

#ifdef WIND_THREADS
#include "hosted_sync.h"
#include "hosted_thread.h"
static WindLock handles = WIND_LOCK_INIT;
static void leave_handles(WindLock **lock) { wind_unlock(*lock); }
#define HANDLE_TABLE() WindLock *guard __attribute__((cleanup(leave_handles))) = &handles; wind_lock(guard)
#else
#define HANDLE_TABLE() ((void)0)
#endif

static Slot *slots;
static uint32_t used, available;
static size_t capacity;

static _Noreturn void fail(const char *operation, const char *message) {
    fprintf(stderr, "Wind: %s: %s\n", operation, message);
    exit(EXIT_FAILURE);
}

static Slot *lookup(WindFfiHandle handle, unsigned type, const char *operation) {
    uint32_t index = (uint32_t)handle.id;
    if (index && index <= used) {
        Slot *slot = &slots[index - 1];
        if (slot->ptr && !slot->closing && slot->type == type && slot->generation == (uint32_t)(handle.id >> 32))
        {
#ifdef WIND_THREADS
            if (slot->owner != wind_thread_id()) fail(operation, "C resource belongs to another thread");
#endif
            return slot;
        }
    }
    WIND_MC_ERROR("C resource is closed or invalid");
    fail(operation, "C resource is closed or invalid");
}

WindFfiHandle wind_ffi_open(void *ptr, unsigned type, const char *operation) {
    HANDLE_TABLE();
    if (!ptr) fail(operation, "C resource constructor returned NULL");
    uintptr_t address = (uintptr_t)ptr;
    for (uint32_t i = 0; i < used; i++)
        if (slots[i].address == address) {
            WIND_MC_ERROR("C resource constructor returned an already owned pointer");
            fail(operation, "C resource constructor returned an already owned pointer");
        }
    if (!available && used == capacity) {
        if (capacity > UINT32_MAX / 2 || capacity > SIZE_MAX / sizeof *slots / 2)
            fail(operation, "C resource table is full");
        size_t next = capacity ? capacity * 2 : 16;
        Slot *grown = realloc(slots, next * sizeof *slots);
        if (!grown) fail(operation, "cannot allocate a C resource slot");
        slots = grown;
        capacity = next;
    }
    uint32_t index = available;
    uint32_t generation = 1;
    if (index) {
        available = slots[index - 1].next;
        generation = slots[index - 1].generation + 1;
    } else index = ++used;
    slots[index - 1] = (Slot){.ptr = ptr, .address = address, .type = type, .generation = generation};
#ifdef WIND_THREADS
    slots[index - 1].owner = wind_thread_id();
#endif
    WIND_MC_OPEN("ffi-handle", index);
    return (WindFfiHandle){((uint64_t)generation << 32) | index};
}

_Noreturn void wind_ffi_out_failed(int status, const char *operation) {
    fprintf(stderr, "Wind: %s: C resource constructor failed (status %d)\n", operation, status);
    exit(EXIT_FAILURE);
}

void *wind_ffi_pin(WindFfiHandle handle, unsigned type, const char *operation) {
    HANDLE_TABLE();
    Slot *slot = lookup(handle, type, operation);
    if (slot->pins == UINT_MAX) fail(operation, "too many nested C resource borrows");
    slot->pins++;
    return slot->ptr;
}

void wind_ffi_unpin(WindFfiHandle handle) {
    HANDLE_TABLE();
    slots[(uint32_t)handle.id - 1].pins--;
}

void wind_ffi_unpin_guard(void *context) { wind_ffi_unpin(*(const WindFfiHandle *)context); }

void *wind_ffi_take(WindFfiHandle handle, unsigned type, const char *operation) {
    HANDLE_TABLE();
    Slot *slot = lookup(handle, type, operation);
    if (slot->pins) {
        WIND_MC_ERROR("cannot close a C resource while it is borrowed");
        fail(operation, "cannot close a C resource while it is borrowed");
    }
    void *ptr = slot->ptr;
    slot->closing = 1;
    slot->ptr = NULL;
    return ptr;
}

#ifdef WIND_THREADS
void wind_ffi_escrow(WindFfiHandle handle, unsigned type) {
    HANDLE_TABLE();
    Slot *slot = lookup(handle, type, "transfer");
    if (slot->pins) fail("transfer", "resource is borrowed");
    slot->owner = 0;
}

static void claim(WindFfiHandle handle, unsigned type, int dropping) {
    HANDLE_TABLE();
    uint32_t index = (uint32_t)handle.id;
    if (!index || index > used) fail("transfer", "invalid resource");
    Slot *slot = &slots[index - 1];
    if (!slot->ptr || slot->type != type || slot->generation != handle.id >> 32 || slot->pins || slot->closing)
        fail("transfer", "resource unavailable");
    if (slot->owner && !(dropping && slot->owner == wind_thread_id()))
        fail("transfer", "resource is not in transit");
    slot->owner = wind_thread_id();
}

void wind_ffi_accept(WindFfiHandle handle, unsigned type) { claim(handle, type, 0); }
void wind_ffi_claim_for_drop(WindFfiHandle handle, unsigned type) { claim(handle, type, 1); }
#endif

void wind_ffi_retire(WindFfiHandle handle) {
    HANDLE_TABLE();
    Slot *slot = &slots[(uint32_t)handle.id - 1];
    WIND_MC_CLOSE("ffi-handle", (uint32_t)handle.id);
    slot->address = 0;
    if (slot->generation < UINT32_MAX) {
        slot->next = available;
        available = (uint32_t)handle.id;
    }
}

void wind_ffi_subscribe(WindFfiSubscription *sub, WindFfiSubscription **target, const char *operation) {
    if (sub->phase != WIND_SUB_IDLE) fail(operation, "C callback registration is already active or changing");
    if (*target) fail(operation, "Wind function already has a retained C callback registration");
    sub->phase = WIND_SUB_STARTING;
    sub->target = target;
    *target = sub;
    WIND_MC_OPEN("ffi-subscription", sub);
}

void wind_ffi_subscribed(WindFfiSubscription *sub) {
    sub->phase = WIND_SUB_ACTIVE;
}

void wind_ffi_unsubscribe(WindFfiSubscription *sub, const char *operation) {
    if (sub->phase != WIND_SUB_ACTIVE || sub->calls)
        fail(operation, "C callback registration is inactive, changing, or executing");
    sub->phase = WIND_SUB_STOPPING;
}

void wind_ffi_unsubscribed(WindFfiSubscription *sub) {
    WIND_MC_CLOSE("ffi-subscription", sub);
    *sub->target = NULL;
    *sub = (WindFfiSubscription){0};
}

void wind_ffi_callback_enter(WindFfiSubscription *sub) {
    if (!sub || sub->phase == WIND_SUB_IDLE)
        fail("callback", "retained C callback called while inactive or on another thread");
    if (sub->calls == UINT_MAX)
        fail("callback", "too many nested retained C callback calls");
    sub->calls++;
}

void wind_ffi_callback_leave(WindFfiSubscription *sub) {
    sub->calls--;
}
