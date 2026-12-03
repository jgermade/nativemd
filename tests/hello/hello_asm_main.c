/* hello-asm-hybrid: the hello ROM with no C at all (every routine original code, run by the
 * hybrid's oracle CPU), and savestates resuming into original code: WaitLoopEnd, which has
 * no C (the hello ROM waits only in its idle loop, so any frame's end is resumable). */
#include "hybrid.h"
#include "hello_layout.h"

static const char *hello_asm_resume(nmd_resume *r)
{
    r->entry = HELLO_ADDR_WAITEND;                /* bra MainLoop: original code */
    return NULL;
}

static const nmd_game hello_asm_game = {
    .name = "hello",
    .resume = hello_asm_resume,
};

int main(int argc, char **argv)
{
    return nmd_hybrid_main(argc, argv, &hello_asm_game);
}
