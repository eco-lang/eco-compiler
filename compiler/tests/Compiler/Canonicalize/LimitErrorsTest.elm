module Compiler.Canonicalize.LimitErrorsTest exposing (suite)

{-| Pins three size limits of `Compiler.IR.Runtime.HeapLimits`: the most fields a
constructor may have, the most fields a record may have, and the largest
constructor index.

The runtime defines the same limits in C++, and nothing in the compiler checks
that the two agree, so a limit must not change here by accident.
`TestLogic.Canonicalize.SizeLimitsTest`, which checks that canonicalization
enforces size limits, reads them from `HeapLimits` and so would follow a change
of them.

The largest constructor index is one below the runtime's `CTOR_RESERVED_MIN`,
the first of the constructor tags that the runtime keeps for itself.

Among what is not tested: `maxStageArity`, `maxNullaryCtorIndex`, and the
runtime's own values.

-}

import Compiler.IR.Runtime.HeapLimits as HeapLimits
import Expect
import Test exposing (Test)


{-| The tests of the pinned numbers.
-}
suite : Test
suite =
    Test.describe "Front-end limit diagnostics (B18, D5)"
        [ Test.test "the limits match HeapLimits" <|
            \_ ->
                Expect.equal ( HeapLimits.maxCtorFields, HeapLimits.maxRecordFields ) ( 2040, 2047 )
        , Test.test "constructor indices stop below the reserved runtime tags (CTOR_RESERVED_MIN 0xFFF0)" <|
            \_ ->
                Expect.equal HeapLimits.maxCtorIndex 0xFFEF
        ]
