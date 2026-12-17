// The eco-run executable: runs a whole-program eco MLIR file in memory on the lazy JIT engine
// (plans/eco-run-jit-07-host-binary.md). The work is in EcoRunDriver.
#include "EcoRunDriver.h"

int main(int argc, char **argv) { return eco::run::runTool(argc, argv); }
