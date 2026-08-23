/*
 * hwtimer - hand-wound timing wheel
 *
 * Lightweight software timer implemented as a fixed-size ring buffer.
 * Time advances only when hwt_advance() is called.
 *
 * Version 1.0
 * C99 / POSIX by default / bare-metal via HWT_CLOCK_NOW replacement
 */
#ifndef HWTIMER_H
#define HWTIMER_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Time source                                                          */
/* ------------------------------------------------------------------ */

/* Monotonically increasing 64-bit time value and duration, in milliseconds
 * by default. The library has no unit-specific code, so other units work as
 * long as HWT_CLOCK_NOW and tick_unit use the same unit. */
typedef uint64_t hwt_time_t;
#define HWT_TIME_NONE  ((hwt_time_t)-1)

#if defined(HWT_ENABLE_CLOCK_INJECTION)
/* Allows tests to inject time from outside the library. */
extern hwt_time_t hwt_test_now;
extern int        hwt_test_clock_fail;
#  define HWT_CLOCK_NOW(pt) \
       (hwt_test_clock_fail ? -1 : (*(pt) = hwt_test_now, 0))
#endif

#if !defined(HWT_CLOCK_NOW)
/* Default time source, implemented in hwtimer.c. Defining POSIX feature-test
 * macros (_POSIX_C_SOURCE / _GNU_SOURCE) in a public header could alter the
 * user's build environment, so the clock_gettime dependency stays private to
 * hwtimer.c. Returns 0 on success or -1 on failure. */
int hwt_default_clock(hwt_time_t *out);
#  define HWT_CLOCK_NOW(pt)  hwt_default_clock(pt)
#endif

/* ------------------------------------------------------------------ */
/* Result codes                                                         */
/* ------------------------------------------------------------------ */

enum {
    HWT_OK           =  0,
    HWT_ERR_PARAM    = -1,  /* Invalid argument */
    HWT_ERR_RANGE    = -2,  /* Delay is zero or exceeds max_delay */
    HWT_ERR_ACTIVE   = -3,  /* Entry is already registered */
    HWT_ERR_NOTFOUND = -4,  /* Entry is not registered */
    HWT_ERR_STATE    = -5,  /* Uninitialized wheel or advance reentry */
    HWT_ERR_STALE    = -6,  /* Wheel was left unadvanced for too long */
    HWT_ERR_CLOCK    = -7   /* Failed to read the clock */
};

/* ------------------------------------------------------------------ */
/* Entry storage is owned by the caller                                 */
/* ------------------------------------------------------------------ */

typedef void (*hwt_cb_t)(void *arg);

#define HWT_STATE_IDLE       0u
#define HWT_STATE_ACTIVE     1u

#define HWT_FLAG_PERIODIC    0x01u  /* Periodic timer */
#define HWT_FLAG_FIRING      0x02u  /* Internal: callback is running */
#define HWT_FLAG_CANCEL_REQ  0x04u  /* Internal: cancellation was requested */
#define HWT_FLAG_IN_FIRE     0x08u  /* Internal: queued to fire */

typedef struct hwt_entry {
    /* --- Library-private fields; callers must not modify them. --- */
    struct hwt_entry *next;
    struct hwt_entry *prev;
    hwt_cb_t          cb;
    void             *arg;
    uint32_t          interval_slots; /* Period in slots; zero for one-shot */
    uint32_t          rearm_off;      /* Internal: rearm offset */
    uint32_t          missed;         /* Expirations missed by the last fire */
    uint32_t          slot;           /* Owning slot index */
    uint64_t          arm_pass;       /* Internal: advance pass that armed it */
    uint8_t           state;
    uint8_t           flags;
} hwt_entry_t;

typedef struct {
    hwt_entry_t *head;
    hwt_entry_t *tail;
} hwt_slot_t;

typedef struct {
    hwt_slot_t  *slots;
    uint32_t     slot_count;   /* N */
    hwt_time_t   tick_unit;
    hwt_time_t   lap;          /* tick_unit * N */
    hwt_time_t   max_delay;    /* tick_unit * (N - 1) */

    uint32_t     cursor;
    hwt_time_t   last_time;
    hwt_time_t   residue;
    uint32_t     active;

    hwt_entry_t *rearm_head;   /* Periodic timers waiting to be rearmed */
    hwt_entry_t *rearm_tail;
    hwt_slot_t   firing;       /* Entries queued to fire */
    uint64_t     pass_id;      /* Advance pass number, starting at 1 */

    uint8_t      initialized;
    uint8_t      in_advance;
} hwt_wheel_t;

#define HWT_DECLARE_STATIC(name, n_slots)          \
    static hwt_slot_t  name##_slots[(n_slots)];    \
    static hwt_wheel_t name

/* ------------------------------------------------------------------ */
/* API                                                                 */
/* ------------------------------------------------------------------ */

void hwt_entry_init(hwt_entry_t *e);

int  hwt_init(hwt_wheel_t *w, hwt_slot_t *slot_array,
              uint32_t slot_count, hwt_time_t tick_unit);

int  hwt_set(hwt_wheel_t *w, hwt_entry_t *e,
             hwt_time_t delay, hwt_cb_t cb, void *arg);

int  hwt_set_periodic(hwt_wheel_t *w, hwt_entry_t *e,
                      hwt_time_t interval, hwt_cb_t cb, void *arg);

int  hwt_reset(hwt_wheel_t *w, hwt_entry_t *e,
               hwt_time_t delay, hwt_cb_t cb, void *arg);

int  hwt_cancel(hwt_wheel_t *w, hwt_entry_t *e);

/* Returns the number of slots advanced, saturated at INT32_MAX.
 * Negative values are errors. */
int32_t hwt_advance(hwt_wheel_t *w);

void hwt_clear(hwt_wheel_t *w);

/* If HWT_LOCK requires a non-null wheel, also define HWT_ENTRY_LOCK(e) and
 * HWT_ENTRY_UNLOCK(e) for entry-only queries. */
int        hwt_is_active(const hwt_entry_t *e);
uint32_t   hwt_missed_count(const hwt_entry_t *e);
uint32_t   hwt_pending_count(const hwt_wheel_t *w);
hwt_time_t hwt_next_expiry(const hwt_wheel_t *w);
hwt_time_t hwt_lap(const hwt_wheel_t *w);
hwt_time_t hwt_max_delay(const hwt_wheel_t *w);

#ifdef __cplusplus
}
#endif
#endif /* HWTIMER_H */
