/* test_coro.c - the coroutines (src/coro.h), whichever backend this build has: values kept
 * across switches, one coroutine run from inside another (the game's and the Z80's), the end
 * of an entry, and one destroyed while suspended. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "../src/coro.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static nmd_coro *outer, *inner;
static int outer_steps, inner_steps;
static double outer_sum, inner_sum;

static void inner_entry(void)
{
    double x = 0.5;
#ifdef __GNUC__
    CHECK(((uintptr_t)__builtin_frame_address(0) & 15) == 0);
#endif
    for (;;) {                                          /* never ends: destroyed suspended */
        inner_steps++;
        x *= 1.5;
        inner_sum += x;
        coro_yield(inner);
    }
}

static int deep(int n)                                  /* yields far down the stack */
{
    volatile char pad[256];
    pad[0] = (char)n;
    if (n == 0) { coro_yield(outer); return pad[0]; }
    return deep(n - 1) + 1;
}

static void outer_entry(void)
{
    double a = 1.25, b = 3.0;
    for (int i = 0; i < 1000; i++) {
        coro_resume(inner);
        a += b * i;
        outer_sum = a;
        outer_steps++;
        coro_yield(outer);
    }
    CHECK(deep(200) == 200);
}

int main(void)
{
    outer = coro_create(outer_entry, 256u * 1024u);
    inner = coro_create(inner_entry, 256u * 1024u);
    CHECK(outer && inner);
    double want = 1.25, x = 0.5, inner_want = 0;
    for (int i = 0; i < 1000; i++) {
        coro_resume(outer);
        want += 3.0 * i;
        if (i < 100) { x *= 1.5; inner_want += x; CHECK(inner_sum == inner_want); }
        CHECK(outer_steps == i + 1 && inner_steps == i + 1);
        CHECK(outer_sum == want);
        CHECK(!coro_done(outer) && !coro_done(inner));
    }
    coro_resume(outer);                                 /* suspended in deep() */
    CHECK(!coro_done(outer));
    coro_resume(outer);
    CHECK(coro_done(outer));
    coro_resume(outer);                                 /* done: nothing */
    CHECK(outer_steps == 1000);
    coro_destroy(outer);
    coro_destroy(inner);
    puts("coro: ok");
    return 0;
}
