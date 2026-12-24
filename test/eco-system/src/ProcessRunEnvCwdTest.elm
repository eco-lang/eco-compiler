module ProcessRunEnvCwdTest exposing (main)

{-| Checks the environment variables and the working directory that `ChildProcess.run` gives a
child. A wrong one would go unnoticed until a child misbehaved.

  - `merge`: a merged variable is seen, and the program's own `HOME` or `PATH` is still there.
  - `override`: a merged variable replaces the program's own.
  - `inherit`: a variable set for the other runs is not set here.
  - `cwd` and `cwd-shell`: the child starts in the given directory, without and with the default
    shell.

A replaced environment is checked in ProcessRunEnvReplaceOrderTest, which the JVM skips because it
checks the exact order.

-}

-- CHECK: merge: ok stdout=merged|home-set| stderr=
-- CHECK: override: ok stdout=overridden| stderr=
-- CHECK: inherit: ok stdout=unset| stderr=
-- CHECK: cwd: ok stdout=/| stderr=
-- CHECK: cwd-shell: ok stdout=/usr| stderr=
-- EXIT: 0

import ChildProcess as P
import Dict
import ProcessTestHelp exposing (describeRun, noShell, simpleRun)


main =
    simpleRun
        [ ( "merge"
          , describeRun
                (P.run "sh"
                    [ "-c", "echo \"$ECO_P5_A\"; if [ -n \"$HOME$PATH\" ]; then echo home-set; fi" ]
                    { noShell | environmentVariables = P.MergeWithEnvironmentVariables (Dict.fromList [ ( "ECO_P5_A", "merged" ) ]) }
                )
          )
        , ( "override"
          , describeRun
                (P.run "sh"
                    [ "-c", "echo \"$PATH\"" ]
                    { noShell | environmentVariables = P.MergeWithEnvironmentVariables (Dict.fromList [ ( "PATH", "overridden" ) ]) }
                )
          )
        , ( "inherit", describeRun (P.run "sh" [ "-c", "echo \"${ECO_P5_A:-unset}\"" ] noShell) )
        , ( "cwd", describeRun (P.run "pwd" [ "-P" ] { noShell | workingDirectory = P.SetWorkingDirectory "/" }) )
        , ( "cwd-shell"
          , describeRun
                (P.run "pwd" [] { noShell | shell = P.DefaultShell, workingDirectory = P.SetWorkingDirectory "/usr" })
          )
        ]
