#pragma once
#include "../ElmE2ETestBase.hpp"

#include <memory>
#include <string>

// REPO_ROOT (= CMAKE_SOURCE_DIR) comes from target_compile_definitions in
// test/CMakeLists.txt; see EcoKernelTest.hpp.
#ifndef REPO_ROOT
#error "REPO_ROOT not defined — add it to target_compile_definitions in test/CMakeLists.txt for this target"
#endif

namespace EcoElmExplorationsTest {

// eco-specific programs over the elm-explorations packages (Tensor, Html.Dom serialisation of
// explorations nodes, eco-test fixtures). The project depends on eco/system, eco/experimental and eco/test
// (the eco-test worker), so the compiler gets all three as local packages; the suite runs in process-output mode, as
// eco-system's does (EcoSystemTest.hpp): CHECK patterns see the program's raw stdout/stderr and
// `-- EXIT: <n>` is enforced. The native JIT and AOT, the JVM and eco's JS target run it; stock
// Elm does not.
inline std::unique_ptr<ElmE2EBase::ElmE2EParallelTestSuite> buildEcoElmExplorationsTestSuite() {
    std::string extraFlags =
        std::string(" --local-package eco/system=") + REPO_ROOT + "/system-kernel" +
        " --local-package eco/experimental=" + REPO_ROOT + "/experimental-kernel" +
        " --local-package eco/test=" + REPO_ROOT + "/eco-test/package";
    return ElmE2EBase::buildTestSuite("eco-elm-explorations", "Eco Elm Explorations E2E",
                                      "eco-elm-explorations/", extraFlags, std::nullopt,
                                      /*checkProcessOutput=*/true);
}

}  // namespace EcoElmExplorationsTest
