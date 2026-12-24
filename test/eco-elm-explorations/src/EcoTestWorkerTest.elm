module EcoTestWorkerTest exposing (main)

{-| `Eco.Test.Worker` is the program that eco-test starts to run the tests of a project. It takes
commands on standard input and answers on standard output, and a mistake in either could leave
eco-test waiting or reading the wrong results.

The program has three plain tests and an indexed suite of one, so its ids are 0 to 3. Standard
input gives it the configuration, `run 0 3` for the plain tests, `labels 3` for the suite's one
id, and `stop`. Results and logs go to the null device, so only the answers are checked:

  - `ready` gives the number of ids and how they are divided.
  - The first `done` gives the end of the range, 448 bytes of results and 8 bytes of log. The
    results are 64 bytes for the three passes together and 384 for the end of the range. The log
    is the line the test "logs" printed.
  - The second `done` adds 63 bytes of results, a header of 48 and the 15 bytes of
    `[["t","sq #0"]]`.
  - The logged line `seen: 1` does not appear on standard output.

The format is described in eco-test/src/ResultFrames.hpp.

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
