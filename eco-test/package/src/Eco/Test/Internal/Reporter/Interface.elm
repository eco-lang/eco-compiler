-- Vendored from mpizenberg/elm-test-runner 6.0.0 (src/ElmTestRunner/Reporter/Interface.elm), BSD-3-Clause,
-- Copyright (c) 2020, Matthieu Pizenberg; see LICENSE_elm-test-runner beside the Eco.Test.Internal modules
-- (and LICENSE_node-test-runner / LICENSE_xml in Vendor/ for the code those name). Renamed from
-- ElmTestRunner.* to Eco.Test.Internal.*; any other change is marked "eco:" (eco-test/package/README.md).

module Eco.Test.Internal.Reporter.Interface exposing (Interface)

{-| Reporter interface.

@docs Interface

-}

import Array exposing (Array)
import Eco.Test.Internal.Result exposing (TestResult)
import Eco.Test.Internal.SeededRunners exposing (Kind)


{-| Interface that must be implemented by a reporter.
The return types are `Maybe String` to know if something (or not)
has to be logged by the reporter.

    onBegin : Int -> Maybe String
    onBegin testsCount = ...

    onResult : TestResult -> Maybe String
    onResult testResult = ...

    onEnd : Result String Kind -> Array TestResult -> Maybe String
    onEnd kindResult allTestResults = ...

-}
type alias Interface =
    { onBegin : Int -> Maybe String
    , onResult : TestResult -> Maybe String
    , onEnd : Result String Kind -> Array TestResult -> Maybe String
    }
