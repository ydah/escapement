/* Randomized stress test for broken links, count drift, and early firing. */
#include "hwtimer.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

hwt_time_t hwt_test_now = 0;
int hwt_test_clock_fail = 0;

#define TICK 50u
#define N    33u
#define M    200
static hwt_slot_t slots[N];
static hwt_wheel_t W;

typedef struct { hwt_entry_t e; hwt_time_t due; hwt_time_t iv; int periodic; int id; } item_t;
static item_t it[M];
static long fires = 0, early = 0, early_periodic = 0;

static void cb(void *arg) {
    item_t *p = arg;
#ifdef HWT_ROUND_CEIL
    if (hwt_test_now < p->due) {
#else
    if (hwt_test_now <= p->due) {
#endif
        if (p->periodic) {
            early_periodic++;      /* Valid when rearming from slot boundaries. */
        } else {
            early++;
            printf("EARLY oneshot id=%d now=%llu due=%llu\n", p->id,
                   (unsigned long long)hwt_test_now, (unsigned long long)p->due);
        }
    }
    fires++;
    if (p->periodic) p->due = hwt_test_now + p->iv;   /* Lower bound for next period. */
}

static unsigned s = 987654321u;
static unsigned rnd(void) { s = s * 1103515245u + 12345u; return s >> 8; }

int main(void) {
    int i; long step;
    hwt_test_now = 0;
    hwt_init(&W, slots, N, TICK);
    for (i = 0; i < M; i++) { hwt_entry_init(&it[i].e); it[i].id = i; }

    for (step = 0; step < 400000; step++) {
        unsigned op = rnd() % 100;
        int idx = (int)(rnd() % M);
        if (op < 40) {                       /* Register. */
            hwt_time_t d = 1 + rnd() % (TICK * (N - 1));
            /* Update the deadline only after successful registration. */
            if (hwt_set(&W, &it[idx].e, d, cb, &it[idx]) == HWT_OK) {
                it[idx].due = hwt_test_now + d;
                it[idx].periodic = 0;
                it[idx].iv = 0;
            }
        } else if (op < 50) {                /* Register periodic timer. */
            hwt_time_t iv = 1 + rnd() % (TICK * (N - 1));
            if (hwt_set_periodic(&W, &it[idx].e, iv, cb, &it[idx]) == HWT_OK) {
                it[idx].due = hwt_test_now + iv;
                it[idx].periodic = 1;
                it[idx].iv = iv;
            }
        } else if (op < 65) {                /* Cancel. */
            hwt_cancel(&W, &it[idx].e);
        } else if (op < 67) {                /* Clear all. */
            hwt_clear(&W);
            for (i = 0; i < M; i++) it[i].periodic = 0;
        } else {                             /* Advance time. */
            hwt_test_now += 1 + rnd() % (TICK * 4);
            hwt_advance(&W);
        }
        /* Verify list integrity and the active counter. */
        if ((step & 0x3FFF) == 0) {
            uint32_t cnt = 0, k;
            for (k = 0; k < N; k++) {
                hwt_entry_t *e = slots[k].head, *prev = NULL;
                while (e) { if (e->prev != prev) { printf("LINK BROKEN\n"); return 1; }
                            if (e->slot != k) { printf("SLOT MISMATCH\n"); return 1; }
                            cnt++; prev = e; e = e->next; }
                if (slots[k].tail != prev) { printf("TAIL BROKEN\n"); return 1; }
            }
            if (cnt != hwt_pending_count(&W)) {
                printf("COUNT MISMATCH %u vs %u\n", cnt, hwt_pending_count(&W));
                return 1;
            }
        }
    }
    printf("stress ok: fires=%ld early_oneshot=%ld early_periodic=%ld pending=%u t=%llu\n",
           fires, early, early_periodic, hwt_pending_count(&W),
           (unsigned long long)hwt_test_now);
    return early ? 1 : 0;
}
