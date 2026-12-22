/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "input_keyboard_win32.h"

#include <string.h>

/* The presenter receives events on its worker; the guest samples elsewhere. */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static SRWLOCK lock = SRWLOCK_INIT;
#else
#include <pthread.h>
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
#define AcquireSRWLockExclusive pthread_mutex_lock
#define ReleaseSRWLockExclusive pthread_mutex_unlock
#endif
static uint8_t held[RECOMP_INPUT_KEY_COUNT], pending[RECOMP_INPUT_KEY_COUNT];
static uint8_t hotkey_pending[RECOMP_INPUT_KEY_COUNT];
static uint8_t swallow[RECOMP_INPUT_KEY_COUNT];
#ifdef _WIN32
static volatile LONG generation;
static volatile LONG text_exit_generation;
static volatile LONG text_wanted;

static uint32_t atomic_load_u32(const volatile LONG *value)
{
    return (uint32_t)InterlockedCompareExchange((volatile LONG *)value, 0, 0);
}

static void atomic_bump_u32(volatile LONG *value)
{
    InterlockedIncrement(value);
}

static bool atomic_load_bool(const volatile LONG *value)
{
    return InterlockedCompareExchange((volatile LONG *)value, 0, 0) != 0;
}

static void atomic_store_bool(volatile LONG *value, bool next)
{
    InterlockedExchange(value, next ? 1 : 0);
}
#else
#include <stdatomic.h>
static _Atomic uint32_t generation;
static _Atomic uint32_t text_exit_generation;
static _Atomic bool text_wanted;

static uint32_t atomic_load_u32(const _Atomic uint32_t *value)
{
    return atomic_load_explicit(value, memory_order_acquire);
}

static void atomic_bump_u32(_Atomic uint32_t *value)
{
    atomic_fetch_add_explicit(value, 1u, memory_order_release);
}

static bool atomic_load_bool(const _Atomic bool *value)
{
    return atomic_load_explicit(value, memory_order_acquire);
}

static void atomic_store_bool(_Atomic bool *value, bool next)
{
    atomic_store_explicit(value, next, memory_order_release);
}
#endif
static char text[64];
static size_t text_size;

static void event_locked(uint32_t key, bool down)
{
    if (!down) swallow[key] = 0u;
    else if (!held[key]) {
        /* Alt+Tab is an OS window switch: swallow Tab until released, even if
           Alt lifts first or the tap finishes before the next sample. */
        if (key == 0x09u && held[0x12u]) swallow[key] = 1u;
        else {
            pending[key] = 1u;
            hotkey_pending[key] = 1u;
        }
    }
    held[key] = (uint8_t)down;
    atomic_bump_u32(&generation);
}

void recomp_input_keyboard_event(uint32_t key, bool down)
{
    if (key >= RECOMP_INPUT_KEY_COUNT) return;
    AcquireSRWLockExclusive(&lock);
    event_locked(key, down);
    ReleaseSRWLockExclusive(&lock);
}

void recomp_input_keyboard_event_char(uint32_t key, bool down, uint32_t character)
{
    const bool queue = character != 0u && character < 0x80u;
    if (key >= RECOMP_INPUT_KEY_COUNT && !queue) return;
    AcquireSRWLockExclusive(&lock);
    if (queue && text_size < sizeof text) text[text_size++] = (char)character;
    if (key < RECOMP_INPUT_KEY_COUNT) event_locked(key, down);
    ReleaseSRWLockExclusive(&lock);
}

void recomp_input_keyboard_reset(void)
{
    AcquireSRWLockExclusive(&lock);
    memset(held, 0, sizeof held);
    memset(pending, 0, sizeof pending);
    memset(hotkey_pending, 0, sizeof hotkey_pending);
    memset(swallow, 0, sizeof swallow);
    text_size = 0u;
    atomic_bump_u32(&generation);
    ReleaseSRWLockExclusive(&lock);
}

void recomp_input_keyboard_sample(uint8_t keys[RECOMP_INPUT_KEY_COUNT])
{
    AcquireSRWLockExclusive(&lock);
    const bool wanted = atomic_load_bool(&text_wanted);
    for (uint32_t i = 0; i < RECOMP_INPUT_KEY_COUNT; ++i) {
        const uint8_t raw = held[i] | pending[i];
        keys[i] = (wanted || swallow[i]) ? 0u : raw;
        pending[i] = 0u;
    }
    ReleaseSRWLockExclusive(&lock);
}

uint32_t recomp_input_keyboard_generation(void)
{
    return atomic_load_u32(&generation);
}

uint32_t recomp_input_keyboard_text_exit_generation(void)
{
    return atomic_load_u32(&text_exit_generation);
}

bool recomp_input_keyboard_poll_key(uint32_t key)
{
    if (key >= RECOMP_INPUT_KEY_COUNT) return false;
    AcquireSRWLockExclusive(&lock);
    const bool down = (held[key] | hotkey_pending[key]) != 0u;
    hotkey_pending[key] = 0u;
    ReleaseSRWLockExclusive(&lock);
    return down;
}

void recomp_input_keyboard_char(uint32_t character)
{
    if (character >= 0x80u) return;
    AcquireSRWLockExclusive(&lock);
    if (text_size < sizeof text) text[text_size++] = (char)character;
    ReleaseSRWLockExclusive(&lock);
}

size_t recomp_input_keyboard_take_text(char *out, size_t capacity)
{
    AcquireSRWLockExclusive(&lock);
    const size_t size = text_size < capacity ? text_size : capacity;
    memcpy(out, text, size);
    text_size = 0u;
    ReleaseSRWLockExclusive(&lock);
    return size;
}

void recomp_input_keyboard_want_text(bool wanted)
{
    AcquireSRWLockExclusive(&lock);
    const bool was_wanted = atomic_load_bool(&text_wanted);
    if (was_wanted != wanted) {
        if (was_wanted && !wanted) {
            memcpy(swallow, held, sizeof swallow);
            memset(pending, 0, sizeof pending);
            memset(hotkey_pending, 0, sizeof hotkey_pending);
            atomic_bump_u32(&text_exit_generation);
        }
        atomic_store_bool(&text_wanted, wanted);
        atomic_bump_u32(&generation);
    }
    ReleaseSRWLockExclusive(&lock);
}

bool recomp_input_keyboard_text_wanted(void)
{
    return atomic_load_bool(&text_wanted);
}
