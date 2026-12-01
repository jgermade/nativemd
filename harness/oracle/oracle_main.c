/* nmd-oracle: the oracle with no game (no Z80 program). Options: oracle_cli.c. */
#include "nativemd/nativemd.h"
#include "oracle.h"

int main(int argc, char **argv) { return nmd_oracle_main(argc, argv, NULL); }
