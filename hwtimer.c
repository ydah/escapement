/* Must precede all includes to expose CLOCK_BOOTTIME and clock_gettime. */
#ifndef _GNU_SOURCE
#  define _GNU_SOURCE 1
#endif

#include "hwtimer.h"
#include <string.h>

/* ------------------------------------------------------------------ */
/* Default time source                                                  */
/* ------------------------------------------------------------------ */

#if !defined(HWT_CLOCK_NOW_OVERRIDDEN) && !defined(HWT_ENABLE_CLOCK_INJECTION)
#include <time.h>

/* CLOCK_BOOTTIME advances during suspend on Linux, which matches the timer's
 * expectation that suspended time counts as elapsed time. */
#if defined(CLOCK_BOOTTIME)
#  define HWT_CLOCK_ID CLOCK_BOOTTIME
#else
#  define HWT_CLOCK_ID CLOCK_MONOTONIC
#endif

int hwt_default_clock(hwt_time_t *out)
{
    struct timespec ts;
    if (!out) return -1;
    if (clock_gettime(HWT_CLOCK_ID, &ts) != 0) return -1;
    *out = (hwt_time_t)ts.tv_sec * 1000u + (hwt_time_t)(ts.tv_nsec / 1000000);
    return 0;
}
#endif

#ifndef HWT_LOCK
#  define HWT_LOCK(w)    ((void)0)
#  define HWT_UNLOCK(w)  ((void)0)
#endif

#ifndef HWT_ENTRY_LOCK
#  define HWT_ENTRY_LOCK(e)    HWT_LOCK(NULL)
#  define HWT_ENTRY_UNLOCK(e)  HWT_UNLOCK(NULL)
#endif

/* ------------------------------------------------------------------ */
/* Doubly linked list operations                                        */
/* ------------------------------------------------------------------ */

static void list_append(hwt_slot_t *s, hwt_entry_t *e)
{
    e->next = NULL;
    e->prev = s->tail;
    if (s->tail) s->tail->next = e;
    else         s->head       = e;
    s->tail = e;
}

static void list_remove(hwt_slot_t *s, hwt_entry_t *e)
{
    if (e->prev) e->prev->next = e->next;
    else         s->head       = e->next;
    if (e->next) e->next->prev = e->prev;
    else         s->tail       = e->prev;
    e->next = e->prev = NULL;
}

/* Move entries that should fire in this pass from s to out. Entries armed in
 * the current pass (arm_pass == pass) form a suffix and remain in s. */
static void split_fireable(hwt_slot_t *s, uint64_t pass, hwt_slot_t *out)
{
    hwt_entry_t *keep = s->head;

    while (keep && keep->arm_pass != pass) keep = keep->next;

    if (keep == s->head) { out->head = out->tail = NULL; return; }

    out->head = s->head;
    if (keep) {
        out->tail       = keep->prev;
        out->tail->next = NULL;
        keep->prev      = NULL;
        s->head         = keep;
    } else {
        out->tail = s->tail;
        s->head = s->tail = NULL;
    }
}

static void rearm_push(hwt_wheel_t *w, hwt_entry_t *e)
{
    e->next = NULL;
    if (w->rearm_tail) w->rearm_tail->next = e;
    else               w->rearm_head       = e;
    w->rearm_tail = e;
}

/* ------------------------------------------------------------------ */
/* Initialization                                                       */
/* ------------------------------------------------------------------ */

void hwt_entry_init(hwt_entry_t *e)
{
    if (e) memset(e, 0, sizeof(*e));
}

int hwt_init(hwt_wheel_t *w, hwt_slot_t *slot_array,
             uint32_t slot_count, hwt_time_t tick_unit)
{
    hwt_time_t now;
    uint32_t i;

    if (!w || !slot_array || slot_count < 2 || slot_count > 65535u ||
        tick_unit == 0 || tick_unit > UINT64_MAX / slot_count)
        return HWT_ERR_PARAM;

    if (HWT_CLOCK_NOW(&now) != 0) return HWT_ERR_CLOCK;

    memset(w, 0, sizeof(*w));
    w->slots      = slot_array;
    w->slot_count = slot_count;
    w->tick_unit  = tick_unit;
    w->lap        = tick_unit * (hwt_time_t)slot_count;
    w->max_delay  = tick_unit * (hwt_time_t)(slot_count - 1u);
    w->last_time  = now;

    for (i = 0; i < slot_count; i++) {
        slot_array[i].head = NULL;
        slot_array[i].tail = NULL;
    }
    w->initialized = 1;
    return HWT_OK;
}

/* ------------------------------------------------------------------ */
/* Registration                                                         */
/* ------------------------------------------------------------------ */

/* Convert delay to a slot offset and link the entry. */
static int arm(hwt_wheel_t *w, hwt_entry_t *e, hwt_time_t delay,
               hwt_cb_t cb, void *arg, uint32_t interval_slots)
{
    hwt_time_t now, pending, total;
    uint32_t   k;

    if (!w || !e || !cb)                     return HWT_ERR_PARAM;
    if (!w->initialized)                     return HWT_ERR_STATE;
    if (e->state == HWT_STATE_ACTIVE)        return HWT_ERR_ACTIVE;
    if (delay == 0 || delay > w->max_delay)  return HWT_ERR_RANGE;

    if (HWT_CLOCK_NOW(&now) != 0)            return HWT_ERR_CLOCK;

    /* Include time elapsed since the previous advance; omitting it could fire
     * the timer before its requested delay. */
    pending = now - w->last_time;
    if (pending >= w->lap - delay ||
        w->residue >= w->lap - delay - pending)
        return HWT_ERR_STALE;
    total = w->residue + pending + delay;

#ifdef HWT_ROUND_CEIL
    k = (uint32_t)(total / w->tick_unit);
    if (total % w->tick_unit) k++;
    if (k == 0) k = 1;
#else
    k = (uint32_t)(total / w->tick_unit) + 1u;   /* floor + 1 */
#endif

    e->cb             = cb;
    e->arg            = arg;
    e->interval_slots = interval_slots;
    e->rearm_off      = 0;
    e->missed         = 0;
    e->flags          = interval_slots ? HWT_FLAG_PERIODIC : 0u;
    e->slot           = (w->cursor + k) % w->slot_count;
    e->state          = HWT_STATE_ACTIVE;
    /* An entry armed during advance must not fire in that same pass. Without
     * this tag, catch-up could place it in an upcoming slot and violate the
     * no-early-fire guarantee. */
    e->arm_pass       = w->in_advance ? w->pass_id : 0u;

    list_append(&w->slots[e->slot], e);
    w->active++;
    return HWT_OK;
}

int hwt_set(hwt_wheel_t *w, hwt_entry_t *e,
            hwt_time_t delay, hwt_cb_t cb, void *arg)
{
    int r;
    if (!w || !e || !cb) return HWT_ERR_PARAM;
    HWT_LOCK(w);
    r = arm(w, e, delay, cb, arg, 0);
    HWT_UNLOCK(w);
    return r;
}

int hwt_set_periodic(hwt_wheel_t *w, hwt_entry_t *e,
                     hwt_time_t interval, hwt_cb_t cb, void *arg)
{
    uint32_t slots;
    int r;

    if (!w || !e || !cb) return HWT_ERR_PARAM;

    HWT_LOCK(w);
    if (!w->initialized) {
        HWT_UNLOCK(w);
        return HWT_ERR_STATE;
    }
    if (interval == 0 || interval > w->max_delay) {
        HWT_UNLOCK(w);
        return HWT_ERR_RANGE;
    }

    slots = (uint32_t)(interval / w->tick_unit);
    if (interval % w->tick_unit) slots++;
    if (slots == 0 || slots > w->slot_count - 1u) {
        HWT_UNLOCK(w);
        return HWT_ERR_RANGE;
    }

    r = arm(w, e, interval, cb, arg, slots);
    HWT_UNLOCK(w);
    return r;
}

int hwt_reset(hwt_wheel_t *w, hwt_entry_t *e,
              hwt_time_t delay, hwt_cb_t cb, void *arg)
{
    int r;
    if (!w || !e) return HWT_ERR_PARAM;
    r = hwt_cancel(w, e);
    if (r != HWT_OK && r != HWT_ERR_NOTFOUND) return r;
    return hwt_set(w, e, delay, cb, arg);
}

/* ------------------------------------------------------------------ */
/* Cancellation                                                         */
/* ------------------------------------------------------------------ */

int hwt_cancel(hwt_wheel_t *w, hwt_entry_t *e)
{
    if (!w || !e) return HWT_ERR_PARAM;

    HWT_LOCK(w);
    if (!w->initialized) {
        HWT_UNLOCK(w);
        return HWT_ERR_STATE;
    }
    if (e->state != HWT_STATE_ACTIVE) {
        HWT_UNLOCK(w);
        return HWT_ERR_NOTFOUND;
    }
    if (e->flags & HWT_FLAG_FIRING) {
        /* A firing periodic timer is not linked to a slot. Mark it so the
         * pending rearm is skipped. */
        e->flags |= HWT_FLAG_CANCEL_REQ;
        HWT_UNLOCK(w);
        return HWT_OK;
    }
    if (e->flags & HWT_FLAG_IN_FIRE) {
        /* The entry is queued to fire in this pass. Removing it here prevents
         * its callback from running. */
        list_remove(&w->firing, e);
        e->flags &= (uint8_t)~HWT_FLAG_IN_FIRE;
        e->state = HWT_STATE_IDLE;
        w->active--;
        HWT_UNLOCK(w);
        return HWT_OK;
    }
    list_remove(&w->slots[e->slot], e);
    e->state = HWT_STATE_IDLE;
    w->active--;
    HWT_UNLOCK(w);
    return HWT_OK;
}

/* ------------------------------------------------------------------ */
/* Advance time                                                         */
/* ------------------------------------------------------------------ */

static void rearm_periodic(hwt_wheel_t *w)
{
    hwt_entry_t *r = w->rearm_head;
    w->rearm_head = w->rearm_tail = NULL;

    while (r) {
        hwt_entry_t *e = r;
        r = e->next;
        e->next = e->prev = NULL;
        e->flags &= (uint8_t)~HWT_FLAG_FIRING;

        if (e->flags & HWT_FLAG_CANCEL_REQ) {
            e->flags &= (uint8_t)~HWT_FLAG_CANCEL_REQ;
            e->state  = HWT_STATE_IDLE;
            continue;
        }
        e->slot     = (w->cursor + e->rearm_off) % w->slot_count;
        e->arm_pass = 0u;
        list_append(&w->slots[e->slot], e);
        w->active++;
    }
}

int32_t hwt_advance(hwt_wheel_t *w)
{
    hwt_time_t now, total;
    uint64_t   steps, fire, i;
    uint32_t   n, cursor_old;

    if (!w) return HWT_ERR_STATE;

    HWT_LOCK(w);
    if (!w->initialized || w->in_advance) {
        HWT_UNLOCK(w);
        return HWT_ERR_STATE;
    }
    if (HWT_CLOCK_NOW(&now) != 0) {
        HWT_UNLOCK(w);
        return HWT_ERR_CLOCK;
    }

    w->in_advance = 1;
    n = w->slot_count;

    total        = w->residue + (now - w->last_time);
    steps        = (uint64_t)(total / w->tick_unit);
    w->residue   = total % w->tick_unit;
    w->last_time = now;
    if (steps && ++w->pass_id == 0) w->pass_id = 1; /* 0 means armed outside a pass */

    fire       = (steps > (uint64_t)n) ? (uint64_t)n : steps;
    cursor_old = w->cursor;
    /* Move the cursor to its final position before firing callbacks so a
     * callback's hwt_set() calculates its delay relative to now. */
    w->cursor  = (uint32_t)((cursor_old + steps) % n);

    for (i = 1; i <= fire; i++) {
        uint32_t     idx = (uint32_t)((cursor_old + i) % n);
        hwt_entry_t *e;

        split_fireable(&w->slots[idx], w->pass_id, &w->firing);
        for (e = w->firing.head; e; e = e->next)
            e->flags |= HWT_FLAG_IN_FIRE;

        /* Reload head every time so callback-driven cancellation of a queued
         * entry takes effect immediately. */
        while ((e = w->firing.head) != NULL) {
            hwt_cb_t cb;
            void *arg;

            list_remove(&w->firing, e);
            e->flags &= (uint8_t)~HWT_FLAG_IN_FIRE;
            w->active--;

            if (e->flags & HWT_FLAG_PERIODIC) {
                uint64_t lag = steps - i;   /* Slots since the firing boundary */
                if (lag < (uint64_t)e->interval_slots) {
                    e->rearm_off = e->interval_slots - (uint32_t)lag;
                    e->missed    = 0;
                } else {
                    /* Do not burst missed callbacks; rephase from now. */
                    uint64_t m = lag / (uint64_t)e->interval_slots;
                    e->missed    = (m > 0xFFFFFFFFull) ? 0xFFFFFFFFu
                                                       : (uint32_t)m;
                    e->rearm_off = e->interval_slots;
                }
                e->flags |= HWT_FLAG_FIRING;  /* State remains ACTIVE. */
                rearm_push(w, e);
            } else {
                e->state = HWT_STATE_IDLE;    /* Become IDLE before the callback. */
            }
            cb = e->cb;
            arg = e->arg;
            HWT_UNLOCK(w);
            cb(arg);
            HWT_LOCK(w);
        }
    }

    rearm_periodic(w);
    w->in_advance = 0;
    HWT_UNLOCK(w);

    return (steps > 0x7FFFFFFFull) ? 0x7FFFFFFF : (int32_t)steps;
}

/* ------------------------------------------------------------------ */
/* Queries                                                              */
/* ------------------------------------------------------------------ */

void hwt_clear(hwt_wheel_t *w)
{
    uint32_t i;
    if (!w) return;

    HWT_LOCK(w);
    if (!w->initialized || w->in_advance) {
        HWT_UNLOCK(w);
        return;
    }
    for (i = 0; i < w->slot_count; i++) {
        hwt_entry_t *e = w->slots[i].head;
        while (e) {
            hwt_entry_t *nx = e->next;
            e->next = e->prev = NULL;
            e->state = HWT_STATE_IDLE;
            e->flags &= (uint8_t)~(HWT_FLAG_FIRING | HWT_FLAG_CANCEL_REQ);
            e = nx;
        }
        w->slots[i].head = w->slots[i].tail = NULL;
    }
    w->active = 0;
    HWT_UNLOCK(w);
}

int hwt_is_active(const hwt_entry_t *e)
{
    int active;
    if (!e) return 0;
    HWT_ENTRY_LOCK(e);
    active = e->state == HWT_STATE_ACTIVE;
    HWT_ENTRY_UNLOCK(e);
    return active;
}

uint32_t hwt_missed_count(const hwt_entry_t *e)
{
    uint32_t missed;
    if (!e) return 0u;
    HWT_ENTRY_LOCK(e);
    missed = e->missed;
    HWT_ENTRY_UNLOCK(e);
    return missed;
}

uint32_t hwt_pending_count(const hwt_wheel_t *w)
{
    uint32_t active;
    if (!w) return 0u;
    HWT_LOCK((hwt_wheel_t *)w);
    active = w->active;
    HWT_UNLOCK((hwt_wheel_t *)w);
    return active;
}

hwt_time_t hwt_next_expiry(const hwt_wheel_t *w)
{
    hwt_time_t now, elapsed, result = HWT_TIME_NONE;
    uint32_t i;

    if (!w) return HWT_TIME_NONE;

    HWT_LOCK((hwt_wheel_t *)w);
    if (!w->initialized || w->active == 0 || HWT_CLOCK_NOW(&now) != 0) {
        HWT_UNLOCK((hwt_wheel_t *)w);
        return HWT_TIME_NONE;
    }

    elapsed = w->residue + (now - w->last_time);

    for (i = 1; i <= w->slot_count; i++) {
        uint32_t idx = (w->cursor + i) % w->slot_count;
        if (w->slots[idx].head) {
            hwt_time_t boundary = w->tick_unit * (hwt_time_t)i;
            result = (boundary > elapsed) ? (boundary - elapsed) : 0;
            break;
        }
    }
    HWT_UNLOCK((hwt_wheel_t *)w);
    return result;
}

hwt_time_t hwt_lap(const hwt_wheel_t *w)       { return w ? w->lap : 0; }
hwt_time_t hwt_max_delay(const hwt_wheel_t *w) { return w ? w->max_delay : 0; }
