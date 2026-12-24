module ProcessRunSignalledTest exposing (main)

{-| A program killed by a signal has no exit code of its own, so `ChildProcess.run` fails with a
`ProgramError` whose `exitCode` is -1, as in node. The test runs a shell that kills itself with
`SIGKILL` and checks that code.

It is separate from ProcessRunExitCodeTest so that the JVM can skip this case alone: the JDK reports
a death by signal n as exit status 128+n.

-}

-- SKIP-JVM: death by signal is exit 128+n on the JVM (JDK)
-- CHECK: signalled: ProgramError -1
-- EXIT: 0

import ChildProcess as P
import ProcessTestHelp exposing (describeRun, noShell, simpleRun)


main =
    simpleRun
        [ ( "signalled", describeRun (P.run "sh" [ "-c", "kill -KILL $$" ] noShell) )
        ]
