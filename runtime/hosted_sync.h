// SPDX-License-Identifier: GPL-3.0-only
// Дополнительное разрешение: LICENSES/Wind-Output-and-Runtime-Exception.txt.
#ifndef WIND_HOSTED_SYNC_H
#define WIND_HOSTED_SYNC_H

#include <stdlib.h>

#ifdef _WIN32
#include <windows.h>
typedef SRWLOCK WindLock;
typedef CONDITION_VARIABLE WindCondition;
#define WIND_LOCK_INIT SRWLOCK_INIT
#define WIND_CONDITION_INIT CONDITION_VARIABLE_INIT
static inline void wind_lock(WindLock *lock) { AcquireSRWLockExclusive(lock); }
static inline int wind_try_lock(WindLock *lock) { return TryAcquireSRWLockExclusive(lock); }
static inline void wind_unlock(WindLock *lock) { ReleaseSRWLockExclusive(lock); }
static inline void wind_wake_all(WindCondition *cond) { WakeAllConditionVariable(cond); }
static inline void wind_wait(WindCondition *cond, WindLock *lock) {
    if (!SleepConditionVariableSRW(cond, lock, INFINITE, 0)) abort();
}
#else
#include <pthread.h>
#include <errno.h>
typedef pthread_mutex_t WindLock;
typedef pthread_cond_t WindCondition;
#define WIND_LOCK_INIT PTHREAD_MUTEX_INITIALIZER
#define WIND_CONDITION_INIT PTHREAD_COND_INITIALIZER
static inline void wind_lock(WindLock *lock) { if (pthread_mutex_lock(lock)) abort(); }
static inline int wind_try_lock(WindLock *lock) {
    int result = pthread_mutex_trylock(lock);
    if (result && result != EBUSY) abort();
    return result == 0;
}
static inline void wind_unlock(WindLock *lock) { if (pthread_mutex_unlock(lock)) abort(); }
static inline void wind_wake_all(WindCondition *cond) { if (pthread_cond_broadcast(cond)) abort(); }
static inline void wind_wait(WindCondition *cond, WindLock *lock) {
    if (pthread_cond_wait(cond, lock)) abort();
}
#endif
#endif
