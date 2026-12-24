/* coro_winfiber.c - Windows fibers backend for coro.h: Windows has no ucontext, and a fiber
 * also keeps the thread's stack bounds and exception state right. */
#include <stdlib.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "coro.h"

struct nmd_coro {
    LPVOID self, caller;
    void (*entry)(void);
    bool   done;
};

static VOID CALLBACK trampoline(LPVOID arg)
{
    nmd_coro *c = arg;
    c->entry();
    c->done = true;
    SwitchToFiber(c->caller);           /* a fiber that returned would end the thread */
}

nmd_coro *coro_create(void (*entry)(void), unsigned stack_size)
{
    nmd_coro *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->entry = entry;
    /* FIBER_FLAG_FLOAT_SWITCH: the floating-point control words too, as swapcontext. */
    c->self = CreateFiberEx(0, stack_size, FIBER_FLAG_FLOAT_SWITCH, trampoline, c);
    if (!c->self) { free(c); return NULL; }
    return c;
}

void coro_destroy(nmd_coro *c)
{
    if (!c) return;
    DeleteFiber(c->self);               /* suspended or done: never the running one */
    free(c);
}

void coro_resume(nmd_coro *c)
{
    if (c->done) return;
    /* Only a fiber can switch to another. The thread stays one: whoever else uses fibers
     * in it finds it ready, and it costs nothing. */
    if (!IsThreadAFiber() && !ConvertThreadToFiberEx(NULL, FIBER_FLAG_FLOAT_SWITCH)) abort();
    c->caller = GetCurrentFiber();
    SwitchToFiber(c->self);
}

void coro_yield(nmd_coro *c)
{
    SwitchToFiber(c->caller);
}

bool coro_done(const nmd_coro *c) { return c->done; }
