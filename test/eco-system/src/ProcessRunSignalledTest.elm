module ProcessRunSignalledTest exposing (main)

{-| A program killed by a signal reports -1, as node does (plans/eco-system-library.md
Phase 5 step 5.4, E.4). Split out of ProcessRunExitCodeTest so that the JVM, where the JDK
reports a death by signal n as exit status 128+n, can skip this case alone.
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
