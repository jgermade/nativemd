/* hello-hybrid: nmd-hybrid with the hello C (hybrid.h), for the savestate tests. */
#include "hybrid.h"

extern const nmd_game hello_game;

int main(int argc, char **argv)
{
    return nmd_hybrid_main(argc, argv, &hello_game);
}
