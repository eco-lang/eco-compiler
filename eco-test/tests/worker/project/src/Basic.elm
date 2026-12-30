module Basic exposing (main)

{-| The ordinary life of a worker: it announces its tests, runs them, and reports each kind of
result.

The plain tests are two passes, one of which writes a `Debug.log`, a failure, a todo, a fuzz test
that passes and one that fails, beside a skipped test. Of the three indexed suites, `squares`
passes, `odd` fails at its even indices, and `none` has size 0, which counts as one failing test,
like an empty `Test.concat`.

-}

import Eco.Test.Worker
import Expect
import Fuzz
import Test exposing (Test)
import Test.Indexed


main : Eco.Test.Worker.Program
main =
    Eco.Test.Worker.worker
        { plain =
            [ Test.describe "plain"
                [ Test.test "passes" (\_ -> Expect.equal 4 (2 + 2))
                , Test.test "fails" (\_ -> Expect.equal 5 (2 + 2))
                , Test.test "logs" (\_ -> Expect.equal 1 (Debug.log "seen" 1))
                , Test.todo "later"
                , Test.fuzz Fuzz.int "fuzz passes" (\n -> Expect.atLeast 0 (n * n))
                , Test.fuzz (Fuzz.intRange 0 1000) "fuzz fails" (\n -> Expect.lessThan 500 n)
                ]
            , Test.skip (Test.test "skipped" (\_ -> Expect.fail "never runs"))
            ]
        , indexed =
            [ Test.Indexed.indexed "squares" 5 (\i -> Test.test "non-negative" (\_ -> Expect.atLeast 0 (i * i)))
            , Test.Indexed.indexed "odd" 4 (\i -> Test.test "is odd" (\_ -> Expect.equal 1 (modBy 2 i)))
            , Test.Indexed.indexed "none" 0 (\_ -> Test.test "never" (\_ -> Expect.pass))
            ]
        }
