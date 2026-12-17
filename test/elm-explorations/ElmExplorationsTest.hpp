#pragma once
#include "../ElmE2ETestBase.hpp"

// Plain programs over the elm-explorations packages (linear-algebra, webgl, test, markdown,
// benchmark) that behave the same under eco and Elm 0.19.1. Their CHECK lines are recorded from
// stock Elm (test/scripts/run-elm-e2e.js --record); the native JIT and AOT, the JVM, eco's JS
// target and stock Elm all run them. The packages come from the registry (downloaded on first use).
namespace ElmExplorationsTest {

inline std::unique_ptr<ElmE2EBase::ElmE2EParallelTestSuite> buildElmExplorationsTestSuite() {
    return ElmE2EBase::buildTestSuite("elm-explorations", "Elm Explorations E2E", "elm-explorations/");
}

}  // namespace ElmExplorationsTest
