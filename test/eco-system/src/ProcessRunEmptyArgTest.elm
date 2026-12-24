module ProcessRunEmptyArgTest exposing (main)

{-| Checks `ChildProcess.run` with empty-string arguments, which the child must get as empty
arguments.

The empty String is a constant in eco's runtime and not a heap object. A kernel that followed the
argument as an address, as it may for other Strings, would abort on an assertion or read stray
memory. The first run prints an empty argument between brackets, and the second counts a single
empty one.

-}

-- CHECK: empty arg: ok stdout=[a][] stderr=
-- CHECK: only empty: ok stdout=1| stderr=
-- EXIT: 0

import ChildProcess as P
import ProcessTestHelp exposing (describeRun, noShell, simpleRun)


main =
    simpleRun
        [ ( "empty arg", describeRun (P.run "printf" [ "[%s][%s]", "a", "" ] noShell) )
        , ( "only empty", describeRun (P.run "sh" [ "-c", "echo $#", "sh", "" ] noShell) )
        ]
