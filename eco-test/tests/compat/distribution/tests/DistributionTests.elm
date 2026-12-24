module DistributionTests exposing (suite)

{-| `Test.fuzzWith` with distributions, reported or expected. Each classifier is true for every
input or for none, so the counts, and whether an expected distribution holds, do not depend on the
inputs drawn. They must not, because native and JVM workers draw other inputs than JavaScript for
the same seed.
-}

import Expect
import Fuzz
import Test exposing (Test, describe, fuzzWith)
import Test.Distribution


{-| Two passing tests, one that fails only because its expected distribution does not hold, and two
whose property is false.
-}
suite : Test
suite =
    describe "Distribution"
        [ fuzzWith
            { runs = 200
            , distribution =
                Test.reportDistribution
                    [ ( "in range", \n -> n >= 0 && n <= 10 )
                    , ( "huge", \n -> n > 100 )
                    ]
            }
            (Fuzz.intRange 0 10)
            "reported, passes"
            (\n -> Expect.atMost 10 n)
        , fuzzWith
            { runs = 100
            , distribution =
                Test.expectDistribution
                    [ ( Test.Distribution.atLeast 50, "in range", \n -> n >= 0 && n <= 10 )
                    , ( Test.Distribution.zero, "negative", \n -> n < 0 )
                    ]
            }
            (Fuzz.intRange 0 10)
            "expected, holds"
            (\n -> Expect.atLeast 0 n)
        , fuzzWith
            { runs = 100
            , distribution =
                Test.expectDistribution
                    [ ( Test.Distribution.atLeast 10, "huge", \n -> n > 100 ) ]
            }
            (Fuzz.intRange 0 10)
            "expected, does not hold"
            (\n -> Expect.atLeast 0 n)
        , fuzzWith
            { runs = 100
            , distribution =
                Test.expectDistribution
                    [ ( Test.Distribution.moreThanZero, "any", \_ -> True ) ]
            }
            (Fuzz.intRange 1 1000)
            "expected, but the property fails"
            (\n -> Expect.lessThan 0 n)
        , fuzzWith
            { runs = 50
            , distribution =
                Test.reportDistribution
                    [ ( "positive", \n -> n > 0 ) ]
            }
            (Fuzz.intRange 1 1000)
            "reported, but the property fails"
            (\n -> Expect.lessThan 0 n)
        ]
