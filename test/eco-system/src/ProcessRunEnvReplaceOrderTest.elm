module ProcessRunEnvReplaceOrderTest exposing (main)

{-| Checks `ChildProcess.run` with the environment replaced: `env` prints exactly the two given
pairs, in order, so nothing of the program's own environment has reached the child.

This is apart from ProcessRunEnvCwdTest so that the JVM, where the JDK builds the child's
environment from a hash map, can skip the check of the order alone.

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
