# Escapement

[![CI](https://github.com/ydah/escapement/actions/workflows/ci.yml/badge.svg)](https://github.com/ydah/escapement/actions/workflows/ci.yml)

Escapement is a small, allocation-free timing wheel for C99. It is designed for
event loops, low-power devices, cooperative schedulers, and bare-metal systems
where time advances only when the application explicitly calls `hwt_advance()`.

## Properties

- O(1) timer registration and cancellation
- No dynamic allocation; callers own the wheel storage and timer entries
- One-shot and automatically rearmed periodic timers
- Monotonic time from `CLOCK_BOOTTIME` on Linux, with `CLOCK_MONOTONIC` fallback
- Injectable clock and lock hooks for tests, bare-metal targets, and critical sections
- No recursion or floating-point operations
- C++-compatible public header

Each wheel has `N` slots of `tick_unit` time units. Its lap is
`tick_unit * N`, and its maximum supported delay is `tick_unit * (N - 1)`.

## Quick start

Add `hwtimer.c` and `hwtimer.h` to your project:

```c
#include "hwtimer.h"
#include <stdio.h>

#define SLOT_COUNT 21u
#define TICK_MS     100u

HWT_DECLARE_STATIC(timer, SLOT_COUNT);
static hwt_entry_t timeout;

static void on_timeout(void *arg)
{
    (void)arg;
    puts("expired");
}

int main(void)
{
    if (hwt_init(&timer, timer_slots, SLOT_COUNT, TICK_MS) != HWT_OK)
        return 1;

    hwt_entry_init(&timeout);
    if (hwt_set(&timer, &timeout, 1000, on_timeout, NULL) != HWT_OK)
        return 1;

    for (;;) {
        /* Wait for I/O or sleep here. */
        if (hwt_advance(&timer) < 0)
            return 1;
    }
}
```

`hwt_advance()` executes callbacks synchronously in the calling context. Call it
often enough that the wheel is not left unadvanced for a full lap before a new
timer is registered; otherwise registration returns `HWT_ERR_STALE`.

## API

```c
void hwt_entry_init(hwt_entry_t *entry);

int hwt_init(hwt_wheel_t *wheel, hwt_slot_t *slots,
             uint32_t slot_count, hwt_time_t tick_unit);
int hwt_set(hwt_wheel_t *wheel, hwt_entry_t *entry,
            hwt_time_t delay, hwt_cb_t callback, void *arg);
int hwt_set_periodic(hwt_wheel_t *wheel, hwt_entry_t *entry,
                     hwt_time_t interval, hwt_cb_t callback, void *arg);
int hwt_reset(hwt_wheel_t *wheel, hwt_entry_t *entry,
              hwt_time_t delay, hwt_cb_t callback, void *arg);
int hwt_cancel(hwt_wheel_t *wheel, hwt_entry_t *entry);
int32_t hwt_advance(hwt_wheel_t *wheel);
```

The header also exposes queries for active timers, missed periodic expirations,
the next expiry, lap duration, and maximum delay. See `hwtimer.h` for the complete
API and result codes.

## Timing behavior

The default mapping uses `floor + 1`: a one-shot callback is never invoked before
its requested delay and is placed on the first slot boundary strictly after it.
Define `HWT_ROUND_CEIL` when compiling `hwtimer.c` to allow firing exactly on a
matching boundary instead.

Periodic timers are rearmed from their slot boundary, so rounding error does not
accumulate. If several periods are missed, the callback runs once, the timer is
rephased, and `hwt_missed_count()` reports the missed count. Because callbacks run
when `hwt_advance()` is called, two observed callback times may be closer together
than the configured period even though their slot boundaries remain periodic.

## Clock and bare-metal use

The default clock returns milliseconds. To use another unit or a platform clock,
define `HWT_CLOCK_NOW(pointer)` when compiling `hwtimer.c`; the macro must write a
monotonically increasing `hwt_time_t` value and return zero on success.

```c
#define HWT_CLOCK_NOW(out) (*(out) = hal_uptime_ms(), 0)
#define HWT_CLOCK_NOW_OVERRIDDEN 1
```

The clock unit and `tick_unit` must match. A 32-bit hardware counter should be
extended to 64 bits by the platform clock implementation before it is returned.

## Concurrency

The default build is not thread-safe. Use the wheel from one execution context,
or define `HWT_LOCK(wheel)` and `HWT_UNLOCK(wheel)` while compiling `hwtimer.c`.
Callbacks run outside the lock. If the wheel lock requires a non-null wheel,
also define `HWT_ENTRY_LOCK(entry)` and `HWT_ENTRY_UNLOCK(entry)` for entry-only
query functions.

`hwt_advance()` is not reentrant for the same wheel and returns `HWT_ERR_STATE`
when called recursively.

## Build and test

```sh
# Production object
cc -std=c99 -Wall -Wextra -Wpedantic -Werror -O2 -c hwtimer.c

# Unit tests with AddressSanitizer and UndefinedBehaviorSanitizer
cc -std=c99 -Wall -Wextra -Wpedantic -Werror -O1 -g \
  -fsanitize=address,undefined -DHWT_ENABLE_CLOCK_INJECTION \
  hwtimer.c test_hwtimer.c -o test
./test

# Randomized invariant stress test
cc -std=c99 -Wall -Wextra -Wpedantic -Werror -O1 -g \
  -fsanitize=address,undefined -DHWT_ENABLE_CLOCK_INJECTION \
  hwtimer.c stress.c -o stress
./stress
```

The GitHub Actions workflow runs both test programs with GCC and Clang under the
default and `HWT_ROUND_CEIL` policies, then checks strict C99 compilation and
C++11 header compatibility.
