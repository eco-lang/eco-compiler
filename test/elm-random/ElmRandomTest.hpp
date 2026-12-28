#pragma once
#include "../ElmE2ETestBase.hpp"

namespace ElmRandomTest {

inline std::unique_ptr<ElmE2EBase::ElmE2EParallelTestSuite> buildElmRandomTestSuite() {
    return ElmE2EBase::buildTestSuite("elm-random", "Elm Random E2E", "elm-random/");
}

}  // namespace ElmRandomTest
