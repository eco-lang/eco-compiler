module FilterTests exposing (suite)

{-| Tests to run with `--filter apple`, the arguments `compat.json` gives both runners. A test is
selected when its own label or that of a group around it contains the text. The two tests that must
be left out both fail, so running one of them shows.
-}

import Compat
import Expect
import Test exposing (Test, describe, test)


{-| Four tests that the filter selects, one of which fails, and two that it leaves out. "inner" is
selected by the label of its group.
-}
suite : Test
suite =
    describe "Filter"
        [ test "apple passes" (\_ -> Expect.equal 4 (Compat.double 2))
        , test "apple fails" (\_ -> Expect.equal 5 (Compat.double 2))
        , test "banana fails" (\_ -> Expect.fail "not selected")
        , describe "apple group"
            [ test "inner" (\_ -> Expect.pass) ]
        , describe "cherry group"
            [ test "inner apple" (\_ -> Expect.pass)
            , test "inner other" (\_ -> Expect.fail "not selected")
            ]
        ]
