/* Verify the timer behavior described by the specification.
 * HWT_ENABLE_CLOCK_INJECTION provides deterministic time. */
#include "hwtimer.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

hwt_time_t hwt_test_now      = 0;
int        hwt_test_clock_fail = 0;

static int g_fail = 0, g_run = 0;
#define CHECK(cond, name) do {                                   \
    g_run++;                                                     \
    if (!(cond)) { g_fail++; printf("  FAIL %s (%s:%d)\n",       \
                                    name, __FILE__, __LINE__); } \
} while (0)

#define TICK 100u
#define N    21u
static hwt_slot_t  slots[N];
static hwt_wheel_t W;

/* --- Recording callback --- */
static int   g_log[256];
static int   g_logn = 0;
static hwt_time_t g_logt[256];
static void rec(void *arg) {
    if (g_logn < 256) { g_logt[g_logn] = hwt_test_now; g_log[g_logn++] = (int)(intptr_t)arg; }
}
static void logclr(void) { g_logn = 0; }

static void boot(void) {
    hwt_test_now = 0; hwt_test_clock_fail = 0;
    hwt_init(&W, slots, N, TICK);
    logclr();
}
static int adv(hwt_time_t t) { hwt_test_now = t; return hwt_advance(&W); }

/* ================================================================== */

static void t1_no_fire_substep(void) {
    hwt_entry_t e; hwt_entry_init(&e);
    boot();
    hwt_set(&W, &e, 100, rec, (void *)1);
    CHECK(adv(30) == 0, "T1 steps=0");
    CHECK(adv(60) == 0, "T1 steps=0 again");
    CHECK(W.residue == 60, "T1 residue accumulates");
    CHECK(g_logn == 0, "T1 nothing fired");
}

static void t2_slot_mapping(void) {
    hwt_entry_t a, b, c; int k;
    boot();
    hwt_entry_init(&a); hwt_entry_init(&b); hwt_entry_init(&c);
    hwt_set(&W, &a,  99, rec, (void *)1);   /* floor(99/100)+1  = 1 */
    hwt_set(&W, &b, 100, rec, (void *)2);   /* floor(100/100)+1 = 2 */
    hwt_set(&W, &c, 101, rec, (void *)3);   /* floor(101/100)+1 = 2 */
    CHECK(a.slot == 1, "T2 delay<tick -> k=1");
#ifdef HWT_ROUND_CEIL
    CHECK(b.slot == 1, "T2 delay==tick -> k=1 (ceil)");
#else
    CHECK(b.slot == 2, "T2 delay==tick -> k=2");
#endif
    CHECK(c.slot == 2, "T2 delay==tick+1 -> k=2");
    (void)k;
}

/* T3/T4: verify T > delay across residue and pending combinations. */
static void t3t4_never_early(void) {
    hwt_time_t r, p, d;
    int ok = 1;
    for (r = 0; r < TICK; r += 7) {
        for (p = 0; p < 300; p += 11) {
            for (d = 1; d <= 500; d += 37) {
                hwt_entry_t e; hwt_entry_init(&e);
                boot();
                adv(r);                      /* Establish residue r. */
                hwt_test_now = r + p;        /* Let p elapse without advance. */
                if (hwt_set(&W, &e, d, rec, (void *)1) != HWT_OK) continue;
                logclr();
                /* Advance in 1 ms steps to find the first firing time. */
                {
                    hwt_time_t t;
                    for (t = r + p; t < r + p + 4000 && g_logn == 0; t += 1)
                        adv(t);
                    if (g_logn == 0) { ok = 0; break; }
#ifdef HWT_ROUND_CEIL
                    if (!(g_logt[0] >= (r + p) + d)) { ok = 0; break; }
#else
                    if (!(g_logt[0] > (r + p) + d)) { ok = 0; break; }
#endif
                }
            }
        }
    }
#ifdef HWT_ROUND_CEIL
    CHECK(ok, "T3/T4 never fires early (ceil, residue+pending)");
#else
    CHECK(ok, "T3/T4 fires strictly later than requested (residue+pending)");
#endif
}

static void t5_stale(void) {
    hwt_entry_t e; hwt_entry_init(&e);
    boot();
    hwt_test_now = TICK * N;                 /* Leave the wheel idle for one lap. */
    CHECK(hwt_set(&W, &e, 100, rec, (void *)1) == HWT_ERR_STALE, "T5 stale");
    adv(TICK * N);
    CHECK(hwt_set(&W, &e, 100, rec, (void *)1) == HWT_OK, "T5 recovers after advance");
}

static void t6t7_range(void) {
    hwt_entry_t e, f;
    boot(); hwt_entry_init(&e); hwt_entry_init(&f);
    CHECK(hwt_set(&W, &e, TICK * (N - 1), rec, (void *)1) == HWT_OK, "T6 max_delay ok");
#ifdef HWT_ROUND_CEIL
    CHECK(e.slot == N - 1, "T6 ceil max_delay lands one slot before cursor");
#else
    CHECK(e.slot == W.cursor, "T6 k==N lands on cursor");
#endif
    CHECK(hwt_set(&W, &f, TICK * (N - 1) + 1, rec, (void *)2) == HWT_ERR_RANGE, "T7 over max");
    CHECK(hwt_set(&W, &f, 0, rec, (void *)2) == HWT_ERR_RANGE, "T7 delay==0");
}

static void t8_big_jump(void) {
    hwt_entry_t es[N]; uint32_t i;
    boot();
    for (i = 0; i < N; i++) {
        hwt_time_t d = TICK * i + 1;              /* k=i+1; populate every slot. */
        if (d > hwt_max_delay(&W)) d = hwt_max_delay(&W);
        hwt_entry_init(&es[i]);
        hwt_set(&W, &es[i], d, rec, (void *)(intptr_t)i);
    }
    CHECK(hwt_pending_count(&W) == N, "T8 all registered");
    adv(TICK * 1000);                        /* Jump far beyond one lap. */
    CHECK(g_logn == (int)N, "T8 every slot fires exactly once");
    CHECK(hwt_pending_count(&W) == 0, "T8 wheel drained");
}

static void t9_full_lap(void) {
    boot();
    adv(TICK * N);
    CHECK(W.cursor == 0, "T9 cursor returns after exactly one lap");
}

static void t10_fifo(void) {
    hwt_entry_t a, b, c;
    boot(); hwt_entry_init(&a); hwt_entry_init(&b); hwt_entry_init(&c);
    hwt_set(&W, &a, 100, rec, (void *)1);
    hwt_set(&W, &b, 100, rec, (void *)2);
    hwt_set(&W, &c, 100, rec, (void *)3);
    adv(1000);
    CHECK(g_logn == 3 && g_log[0] == 1 && g_log[1] == 2 && g_log[2] == 3,
          "T10 FIFO within a slot");
}

/* T11: self-rearming from a callback cannot fire again in the same advance. */
static hwt_entry_t g_self;
static int g_self_count = 0;
static void self_rearm(void *arg) {
    (void)arg;
    g_self_count++;
    if (g_self_count < 50) hwt_set(&W, &g_self, 100, self_rearm, NULL);
}
static void t11_self_rearm(void) {
    boot(); hwt_entry_init(&g_self); g_self_count = 0;
    hwt_set(&W, &g_self, 100, self_rearm, NULL);
    adv(1000);                                /* Advance 10 steps. */
    CHECK(g_self_count == 1, "T11 self re-arm does not re-fire in same pass");
}

/* T12: cancel another entry from a callback. */
static hwt_entry_t g_victim;
static void killer(void *arg) { (void)arg; hwt_cancel(&W, &g_victim); }
static void t12_cancel_other(void) {
    hwt_entry_t k;
    boot(); hwt_entry_init(&k); hwt_entry_init(&g_victim);
    hwt_set(&W, &k, 100, killer, NULL);
    hwt_set(&W, &g_victim, 100, rec, (void *)9);   /* Later in the same slot. */
    adv(1000);
    CHECK(g_logn == 0, "T12 victim cancelled from callback");
    CHECK(!hwt_is_active(&g_victim), "T12 victim idle");
}

static void t13t14_cancel_and_active(void) {
    hwt_entry_t e;
    boot(); hwt_entry_init(&e);
    hwt_set(&W, &e, 100, rec, (void *)1);
    adv(1000);
    CHECK(hwt_cancel(&W, &e) == HWT_ERR_NOTFOUND, "T13 cancel after fire");
    hwt_set(&W, &e, 100, rec, (void *)1);
    CHECK(hwt_set(&W, &e, 200, rec, (void *)2) == HWT_ERR_ACTIVE, "T14 double set");
    CHECK(hwt_is_active(&e), "T14 original registration intact");
}

/* T15: reject advance reentry. */
static int g_reent = 0;
static void reenter(void *arg) { (void)arg; g_reent = hwt_advance(&W); }
static void t15_reentrancy(void) {
    hwt_entry_t e;
    boot(); hwt_entry_init(&e);
    hwt_set(&W, &e, 100, reenter, NULL);
    adv(1000);
    CHECK(g_reent == HWT_ERR_STATE, "T15 advance reentry rejected");
}

static void t16_clock_fail(void) {
    hwt_entry_t e;
    uint32_t cur; hwt_time_t res;
    boot(); hwt_entry_init(&e);
    hwt_set(&W, &e, 100, rec, (void *)1);
    adv(50);
    cur = W.cursor; res = W.residue;
    hwt_test_clock_fail = 1;
    CHECK(hwt_advance(&W) == HWT_ERR_CLOCK, "T16 advance reports clock error");
    CHECK(hwt_set(&W, &e, 100, rec, (void *)1) == HWT_ERR_ACTIVE ||
          hwt_set(&W, &e, 100, rec, (void *)1) == HWT_ERR_CLOCK, "T16 set guarded");
    CHECK(W.cursor == cur && W.residue == res, "T16 state unchanged on failure");
    hwt_test_clock_fail = 0;
}

static void t17_clear(void) {
    hwt_entry_t a, b;
    boot(); hwt_entry_init(&a); hwt_entry_init(&b);
    hwt_set(&W, &a, 100, rec, (void *)1);
    hwt_set(&W, &b, 500, rec, (void *)2);
    hwt_clear(&W);
    CHECK(!hwt_is_active(&a) && !hwt_is_active(&b), "T17 entries idle after clear");
    CHECK(hwt_pending_count(&W) == 0, "T17 count zero");
    adv(5000);
    CHECK(g_logn == 0, "T17 nothing fires after clear");
}

/* T18: irregular advance calls do not cause periodic drift. */
static void t18_periodic_no_drift(void) {
    hwt_entry_t p;
    hwt_time_t t = 0;
    int i, ok = 1;
    boot(); hwt_entry_init(&p);
    hwt_set_periodic(&W, &p, 600, rec, (void *)7);   /* 6 slots */

    /* First measure firing times while advancing once per tick. */
    for (t = 0; t <= 6000; t += TICK) adv(t);
    CHECK(g_logn >= 9, "T18 periodic fired repeatedly");
    for (i = 1; i < g_logn; i++)
        if (g_logt[i] - g_logt[i - 1] != 600) ok = 0;
    CHECK(ok, "T18 exact 600ms period under regular advance");

    /* Then verify long-term firing count under irregular advances. */
    {
        int count = 0;
        unsigned seed = 12345;
        hwt_entry_t q; hwt_entry_init(&q);
        boot();
        hwt_set_periodic(&W, &q, 600, rec, (void *)7);
        t = 0;
        while (t < 60000) {
            seed = seed * 1103515245u + 12345u;
            t += 1 + (seed >> 16) % 200;      /* Random interval from 1 to 200 ms. */
            if (t > 60000) t = 60000;
            adv(t);
        }
        count = g_logn;
        /* Ideal count is 60000/600=100; rounding and first fire allow -2. */
        CHECK(count >= 98 && count <= 100, "T18 no cumulative drift (irregular)");
        if (!(count >= 98 && count <= 100)) printf("    count=%d\n", count);
    }
}

/* T19: a periodic timer can cancel itself from its callback. */
static hwt_entry_t g_per;
static int g_per_count = 0;
static void per_stop(void *arg) {
    (void)arg;
    g_per_count++;
    if (g_per_count == 3) hwt_cancel(&W, &g_per);
}
static void t19_self_cancel(void) {
    hwt_time_t t;
    boot(); hwt_entry_init(&g_per); g_per_count = 0;
    hwt_set_periodic(&W, &g_per, 300, per_stop, NULL);
    for (t = 0; t <= 10000; t += TICK) adv(t);
    CHECK(g_per_count == 3, "T19 periodic stops via self-cancel");
    CHECK(!hwt_is_active(&g_per), "T19 entry idle after self-cancel");
    CHECK(hwt_pending_count(&W) == 0, "T19 not re-armed");
}

/* T20: report missed periodic expirations. */
static void t20_missed(void) {
    hwt_entry_t p;
    boot(); hwt_entry_init(&p);
    hwt_set_periodic(&W, &p, 300, rec, (void *)5);
    adv(300); logclr();
    adv(5000);                                /* Three-slot period versus 47-slot lag. */
    CHECK(g_logn == 1, "T20 missed rounds fire only once");
    CHECK(hwt_missed_count(&p) > 0, "T20 missed count reported");
    CHECK(hwt_is_active(&p), "T20 still armed after re-phase");
}

/* T21: interval is not a multiple of tick_unit. */
static void t21_non_multiple(void) {
    hwt_entry_t p;
    hwt_time_t t;
    int i, ok = 1;
    boot(); hwt_entry_init(&p);
    hwt_set_periodic(&W, &p, 250, rec, (void *)3);   /* -> 3 slots = 300ms */
    for (t = 0; t <= 5000; t += TICK) adv(t);
    CHECK(g_logn >= 8, "T21 fired repeatedly");
    for (i = 1; i < g_logn; i++)
        if (g_logt[i] - g_logt[i - 1] != 300) ok = 0;
    CHECK(ok, "T21 stable rounded period (300ms)");
}

/* T22: registration during catch-up cannot fire in the same pass. */
static hwt_entry_t g_late;
static hwt_time_t  g_late_set_at = 0;
static void set_from_cb(void *arg) {
    (void)arg;
    g_late_set_at = hwt_test_now;
    hwt_set(&W, &g_late, 300, rec, (void *)77);
}
static void t22_arm_during_catchup(void) {
    hwt_entry_t trig;
    boot(); hwt_entry_init(&trig); hwt_entry_init(&g_late);
    hwt_set(&W, &trig, 100, set_from_cb, NULL);
    adv(1500);                       /* Advance 15 slots at once. */
    CHECK(g_logn == 0, "T22 entry armed during catch-up does not fire in same pass");
    CHECK(hwt_is_active(&g_late), "T22 still armed");
    {
        hwt_time_t x;
        for (x = 1500; x < 4000 && g_logn == 0; x += 1) adv(x);
#ifdef HWT_ROUND_CEIL
        CHECK(g_logn == 1 && g_logt[0] >= g_late_set_at + 300,
              "T22 never fires early (ceil)");
#else
        CHECK(g_logn == 1 && g_logt[0] > g_late_set_at + 300,
              "T22 fires strictly later than requested");
#endif
    }
}

/* T23: cancel later entries from a callback, including the same slot. */
static hwt_entry_t g_v2, g_v3;
static void killer2(void *arg) {
    (void)arg;
    hwt_cancel(&W, &g_v2);           /* Immediately following entry. */
    hwt_cancel(&W, &g_v3);           /* Entry in another slot. */
}
static void t23_cancel_queued(void) {
    hwt_entry_t k;
    boot(); hwt_entry_init(&k); hwt_entry_init(&g_v2); hwt_entry_init(&g_v3);
    hwt_set(&W, &k,    100, killer2, NULL);
    hwt_set(&W, &g_v2, 100, rec, (void *)2);   /* Same slot. */
    hwt_set(&W, &g_v3, 500, rec, (void *)3);   /* Later slot. */
    adv(2000);
    CHECK(g_logn == 0, "T23 both victims cancelled from callback");
    CHECK(hwt_pending_count(&W) == 0, "T23 pending count consistent");
}

/* T24: keep only the suffix appended to a slot during the current pass. */
static hwt_entry_t g_suffix;
static void arm_suffix(void *arg) {
    (void)arg;
    hwt_set(&W, &g_suffix, 101, rec, (void *)77);
}
static void t24_keep_current_pass_suffix(void) {
    hwt_entry_t trigger, old;
    boot();
    hwt_entry_init(&trigger); hwt_entry_init(&old); hwt_entry_init(&g_suffix);
    hwt_set(&W, &trigger, 1, arm_suffix, NULL);      /* slot 1 */
    hwt_set(&W, &old, 101, rec, (void *)2);         /* slot 2 */
    adv(TICK * N);                                  /* final cursor = 0 */
    CHECK(g_logn == 1 && g_log[0] == 2,
          "T24 old prefix fires, current-pass suffix stays queued");
    CHECK(hwt_is_active(&g_suffix), "T24 suffix remains active");
    adv(TICK * N + 200);
    CHECK(g_logn == 2 && g_log[1] == 77, "T24 suffix fires next pass");
}

static void t25_reset(void) {
    hwt_entry_t e;
    boot(); hwt_entry_init(&e);
    CHECK(hwt_set(&W, &e, 100, rec, (void *)1) == HWT_OK, "T25 initial set");
    CHECK(hwt_reset(&W, &e, 500, rec, (void *)2) == HWT_OK,
          "T25 active reset");
    CHECK(hwt_pending_count(&W) == 1, "T25 reset keeps one registration");
    adv(1000);
    CHECK(g_logn == 1 && g_log[0] == 2, "T25 reset replaces callback and delay");
}

static void extra_next_expiry(void) {
    hwt_entry_t e;
    boot(); hwt_entry_init(&e);
    CHECK(hwt_next_expiry(&W) == HWT_TIME_NONE, "X next_expiry empty");
    hwt_set(&W, &e, 250, rec, (void *)1);            /* k=3 -> 300ms */
    CHECK(hwt_next_expiry(&W) == 300, "X next_expiry from boundary");
    adv(150);
    CHECK(hwt_next_expiry(&W) == 150, "X next_expiry after partial advance");
}

static void adversarial_boundaries(void) {
    hwt_wheel_t w = {0};
    hwt_slot_t edge_slots[2];
    hwt_entry_t e;

    hwt_entry_init(&e);
    CHECK(hwt_init(&w, edge_slots, 2, UINT64_MAX) == HWT_ERR_PARAM,
          "X lap overflow rejected");

    hwt_test_now = 0;
    CHECK(hwt_init(&w, edge_slots, 2, 1) == HWT_OK, "X tiny wheel init");
    hwt_test_now = UINT64_MAX;
    CHECK(hwt_set(&w, &e, 1, rec, NULL) == HWT_ERR_STALE,
          "X stale calculation cannot wrap");

    hwt_entry_init(&e);
    hwt_test_now = 0;
    CHECK(hwt_init(&w, edge_slots, 2, UINT64_MAX / 2) == HWT_OK,
          "X large valid wheel init");
    hwt_test_now = UINT64_MAX / 2 - 1;
    CHECK(hwt_set(&w, &e, UINT64_MAX / 2, rec, NULL) == HWT_OK,
          "X large valid delay arms");
    CHECK(e.slot == 0, "X rounding calculation cannot wrap");

    CHECK(hwt_set_periodic(NULL, &e, 1, rec, NULL) == HWT_ERR_PARAM,
          "X periodic null wheel");
    w.initialized = 0;
    hwt_entry_init(&e);
    CHECK(hwt_cancel(&w, &e) == HWT_ERR_STATE, "X cancel uninitialized wheel");

    hwt_test_now = 0;
    CHECK(hwt_init(&w, edge_slots, 2, 1) == HWT_OK, "X saturation wheel init");
    hwt_entry_init(&e);
    logclr();
    CHECK(hwt_set(&w, &e, 1, rec, NULL) == HWT_OK, "X saturation timer set");
    hwt_test_now = (hwt_time_t)INT32_MAX + 100u;
    CHECK(hwt_advance(&w) == INT32_MAX && g_logn == 1,
          "X huge advance saturates return and fires once");

    hwt_test_now = 0;
    CHECK(hwt_init(&w, edge_slots, 2, 100) == HWT_OK, "X pass wrap wheel init");
    hwt_entry_init(&e);
    logclr();
    CHECK(hwt_set(&w, &e, 1, rec, NULL) == HWT_OK, "X pass wrap timer set");
    w.pass_id = UINT64_MAX;
    hwt_test_now = 100;
    CHECK(hwt_advance(&w) == 1 && w.pass_id == 1 && g_logn == 1,
          "X pass id wrap cannot suppress expiry");

    hwt_test_now = 0;
    CHECK(hwt_init(&w, edge_slots, 2, 1) == HWT_OK,
          "X missed saturation wheel init");
    hwt_entry_init(&e);
    logclr();
    CHECK(hwt_set_periodic(&w, &e, 1, rec, NULL) == HWT_OK,
          "X missed saturation timer set");
    hwt_test_now = UINT64_MAX;
    CHECK(hwt_advance(&w) == INT32_MAX && g_logn == 1 &&
          hwt_missed_count(&e) == UINT32_MAX && hwt_is_active(&e),
          "X missed count and advance return saturate");
}

int main(void) {
    printf("hwtimer test\n");
    t1_no_fire_substep();
    t2_slot_mapping();
    t3t4_never_early();
    t5_stale();
    t6t7_range();
    t8_big_jump();
    t9_full_lap();
    t10_fifo();
    t11_self_rearm();
    t12_cancel_other();
    t13t14_cancel_and_active();
    t15_reentrancy();
    t16_clock_fail();
    t17_clear();
    t18_periodic_no_drift();
    t19_self_cancel();
    t20_missed();
    t21_non_multiple();
    t22_arm_during_catchup();
    t23_cancel_queued();
    t24_keep_current_pass_suffix();
    t25_reset();
    extra_next_expiry();
    adversarial_boundaries();
    printf("%d checks, %d failures\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
