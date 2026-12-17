module EcoTestWorkerTest exposing (main)

{-| eco/test's worker (`Eco.Test.Worker`, plans/eco-0.3.0-elm-explorations-10-eco-test-package-and-worker.md)
driven through standard input as plan 11's supervisor drives it: the config line, `run 0 3` over the plain tests,
`labels 3` for the indexed suite's one id, then `stop`. Results and logs go to the null device and the slot is
off, so only the protocol lines on stdout are checked: their byte counts are those of the frames the worker
wrote (three passes in one PassRun frame of 64 bytes and a RangeDone of 384; a Labels frame of 48 bytes plus
its 15 bytes of JSON, [["t","sq #0"]]) and of the one Debug.log line it captured, which must not reach stdout.
-}

-- STDIN: {"version":1,"worker":0,"seed":1,"fuzz":10,"filter":null,"report":"consoleNoColor","verbosity":0,"recordAll":false,"results":"/dev/null","log":"/dev/null","slot":""}\n
-- STDIN: run 0 3\n
-- STDIN: labels 3\n
-- STDIN: stop\n
-- CHECK: ET1 ready 4 {"kind":"Plain","plain":3,"suites":[{"name":"sq","first":3,"size":1,"queued":true}]}
-- CHECK: ET1 done 3 448 8
-- CHECK: ET1 done 3 511 8
-- CHECK-NOT: seen: 1
-- EXIT: 0

import Eco.Test.Worker
import Expect
import Fuzz
import Test
import Test.Indexed


main : Eco.Test.Worker.Program
main =
    Eco.Test.Worker.worker
        { plain =
            [ Test.describe "worker"
                [ Test.test "passes" (\_ -> Expect.equal 4 (2 + 2))
                , Test.test "logs" (\_ -> Expect.equal 1 (Debug.log "seen" 1))
                , Test.fuzz Fuzz.int "fuzz" (\n -> Expect.atLeast 0 (n * n))
                ]
            ]
        , indexed = [ Test.Indexed.indexed "sq" 1 (\i -> Test.test "t" (\_ -> Expect.atLeast 0 i)) ]
        }
