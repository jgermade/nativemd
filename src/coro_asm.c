/*
 * coro_asm.c - backend for coro.h with a context switch of its own, for systems without
 * ucontext (Android's libc has no makecontext): x86-64 (System V) and AArch64, in the
 * assembly GCC and Clang take. Only what the C calling convention asks a function to keep is
 * saved, on the stack left: unlike swapcontext, no system call and no signal mask.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "coro.h"

#if !(defined(__x86_64__) || defined(__aarch64__)) || defined(_WIN32)
#error "coro_asm.c: x86-64 (System V) and AArch64 only"
#endif

struct nmd_coro {
    void  *self, *caller;       /* the stack pointers of the sides not running */
    void (*entry)(void);
    void  *stack;
    bool   done;
};

static nmd_coro *current;

/* Saves the registers on the stack, the stack pointer in *save, and goes on at `load`. */
void nmd_coro_switch(void **save, void *load);

#if defined(__APPLE__)
#define SYMBOL "_nmd_coro_switch"
#define DECLARE ".globl " SYMBOL "\n.private_extern " SYMBOL "\n"
#else
#define SYMBOL "nmd_coro_switch"
#define DECLARE ".globl " SYMBOL "\n.hidden " SYMBOL "\n.type " SYMBOL ", %function\n"
#endif

#if defined(__x86_64__)
/* rbx, rbp, r12-r15, and the control words of SSE and the x87. */
enum { FRAME_WORDS = 8, FRAME_PC = 7 };
__asm__(
    ".text\n.p2align 4\n" DECLARE SYMBOL ":\n"
    "    pushq %rbp\n    pushq %rbx\n    pushq %r12\n    pushq %r13\n    pushq %r14\n    pushq %r15\n"
    "    subq $8, %rsp\n    stmxcsr (%rsp)\n    fnstcw 4(%rsp)\n"
    "    movq %rsp, (%rdi)\n    movq %rsi, %rsp\n"
    "    ldmxcsr (%rsp)\n    fldcw 4(%rsp)\n    addq $8, %rsp\n"
    "    popq %r15\n    popq %r14\n    popq %r13\n    popq %r12\n    popq %rbx\n    popq %rbp\n"
    "    ret\n");
#else
/* x19-x30 and d8-d15; x30 is where it goes on. */
enum { FRAME_WORDS = 20, FRAME_PC = 11 };
__asm__(
    ".text\n.p2align 4\n" DECLARE SYMBOL ":\n"
    "    sub sp, sp, #160\n"
    "    stp x19, x20, [sp, #0]\n    stp x21, x22, [sp, #16]\n    stp x23, x24, [sp, #32]\n"
    "    stp x25, x26, [sp, #48]\n   stp x27, x28, [sp, #64]\n    stp x29, x30, [sp, #80]\n"
    "    stp d8, d9, [sp, #96]\n     stp d10, d11, [sp, #112]\n"
    "    stp d12, d13, [sp, #128]\n  stp d14, d15, [sp, #144]\n"
    "    mov x9, sp\n    str x9, [x0]\n    mov sp, x1\n"
    "    ldp x19, x20, [sp, #0]\n    ldp x21, x22, [sp, #16]\n    ldp x23, x24, [sp, #32]\n"
    "    ldp x25, x26, [sp, #48]\n   ldp x27, x28, [sp, #64]\n    ldp x29, x30, [sp, #80]\n"
    "    ldp d8, d9, [sp, #96]\n     ldp d10, d11, [sp, #112]\n"
    "    ldp d12, d13, [sp, #128]\n  ldp d14, d15, [sp, #144]\n"
    "    add sp, sp, #160\n    ret\n");
#endif

static void trampoline(void)
{
    nmd_coro *c = current;
    c->entry();
    c->done = true;
    nmd_coro_switch(&c->self, c->caller);
    abort();                                            /* a finished coroutine is not resumed */
}

nmd_coro *coro_create(void (*entry)(void), unsigned stack_size)
{
    nmd_coro *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->stack = malloc(stack_size);
    if (!c->stack) { free(c); return NULL; }
    c->entry = entry;
    /* The frame a switch leaves, as if trampoline's caller had made one. Above it, a word:
     * on x86-64 the stack is 16-aligned + 8 at a function's entry (its return address). */
    uintptr_t top = ((uintptr_t)c->stack + stack_size) & ~(uintptr_t)15;
    uint64_t *frame = (uint64_t *)top - 2 - FRAME_WORDS;
#if defined(__x86_64__)
    frame++;                                            /* after ret: top - 8 */
#endif
    memset(frame, 0, (size_t)(top - (uintptr_t)frame));
#if defined(__x86_64__)
    uint32_t mxcsr;
    uint16_t fcw;
    __asm__("stmxcsr %0\n\tfnstcw %1" : "=m"(mxcsr), "=m"(fcw));
    frame[0] = (uint64_t)fcw << 32 | mxcsr;
#endif
    frame[FRAME_PC] = (uint64_t)(uintptr_t)trampoline;
    c->self = frame;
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
    nmd_coro *prev = current;
    current = c;
    nmd_coro_switch(&c->caller, c->self);
    current = prev;
}

void coro_yield(nmd_coro *c)
{
    nmd_coro_switch(&c->self, c->caller);
}

bool coro_done(const nmd_coro *c) { return c->done; }
