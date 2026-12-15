module ProcessRunEnvReplaceOrderTest exposing (main)

{-| `run` with the environment replaced: the child sees exactly the given pairs, in
order (plans/eco-system-library.md Phase 5 step 5.4). Split out of ProcessRunEnvCwdTest
so that the JVM, where the JDK builds the child's environment from a hash map, can skip
the order check alone.
-}

-- SKIP-JVM: environment order is the JDK's
-- CHECK: replace: ok stdout=ECO_P5_A=replaced|ECO_P5_B=b| stderr=
-- EXIT: 0

import ChildProcess as P
import Dict
import ProcessTestHelp exposing (describeRun, noShell, simpleRun)


main =
    simpleRun
        [ ( "replace"
          , describeRun
                (P.run "env"
                    []
                    { noShell
                        | environmentVariables =
                            P.ReplaceEnvironmentVariables (Dict.fromList [ ( "ECO_P5_A", "replaced" ), ( "ECO_P5_B", "b" ) ])
                    }
                )
          )
        ]
