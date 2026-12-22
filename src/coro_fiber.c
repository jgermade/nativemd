/* coro_fiber.c - Emscripten fibers backend for coro.h (WebAssembly). The program must be
 * linked with -sASYNCIFY: a switch unwinds the C frames into asyncify_stack. */
#include <stdlib.h>
#include <emscripten/fiber.h>

#include "coro.h"

#define ASYNCIFY_STACK_SIZE (64u * 1024u)               /* the frames' locals, call by call */

struct nmd_coro {
    emscripten_fiber_t self, caller;
    void     (*entry)(void);
    void      *stack;
    bool       done;
    _Alignas(16) char self_frames[ASYNCIFY_STACK_SIZE], caller_frames[ASYNCIFY_STACK_SIZE];
};

static void trampoline(void *arg)
{
    nmd_coro *c = arg;
    c->entry();
    c->done = true;
    emscripten_fiber_swap(&c->self, &c->caller);
}

nmd_coro *coro_create(void (*entry)(void), unsigned stack_size)
{
    nmd_coro *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->stack = aligned_alloc(16, (stack_size + 15u) & ~15u);
    if (!c->stack) { free(c); return NULL; }
    c->entry = entry;
    emscripten_fiber_init(&c->self, trampoline, c, c->stack, (stack_size + 15u) & ~15u,
                          c->self_frames, sizeof c->self_frames);
    /* the caller's stack bounds; its place in it is saved at each swap */
    emscripten_fiber_init_from_current_context(&c->caller, c->caller_frames, sizeof c->caller_frames);
    return c;
}

void coro_destroy(nmd_coro *c)
{
    if (!c) return;
    free(c->stack);
    free(c);
}

void coro_resume(nmd_coro *c)
{
    if (c->done) return;
    emscripten_fiber_swap(&c->caller, &c->self);
}

void coro_yield(nmd_coro *c)
{
    emscripten_fiber_swap(&c->self, &c->caller);
}

bool coro_done(const nmd_coro *c) { return c->done; }
