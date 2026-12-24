// The `main` function of `eco-run`, which runs an Elm program in memory, straight from the MLIR file that the eco
// compiler wrote for the whole program.
//
// It is all that this file holds. The work is done by the library behind `EcoRunDriver.h`, so a program that has a
// `main` of its own can link that library too. Two executables are made from this file. `eco-run` links the ordinary
// build of the library, and the test host `eco-run-tiertest` links one compiled with extra switches for testing
// tiering, the recompiling of much-used code at a higher optimisation level.
#include "EcoRunDriver.h"

/// Runs `eco-run` for the command line `argv` and returns the exit status that `eco::run::runTool` gives.
int main(int argc, char **argv) { return eco::run::runTool(argc, argv); }
