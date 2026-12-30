module ProcessRunExitCodeTest exposing (main)

{-| Checks that `ChildProcess.run` reports a non-zero exit as a `ProgramError` with the exit code
and the output so far, so that a failed program is not taken for a successful one.

  - `exit3`: a command of the default shell that exits with 3.
  - `noshell`: a program run without a shell that writes to both streams and exits with 3.
  - `notfound-in-shell`: a program the shell cannot find, for which the shell exits with 127.

A program killed by a signal, which is reported as -1 as Node does, is checked in
ProcessRunSignalledTest, which the JVM skips.

-}

-- CHECK: exit3: ProgramError 3 stdout= stderr=
-- CHECK: noshell: ProgramError 3 stdout=out| stderr=err|
-- CHECK: notfound-in-shell: ProgramError 127
-- EXIT: 0

import ChildProcess as P
import ProcessTestHelp exposing (describeRun, noShell, simpleRun)


main =
    simpleRun
        [ ( "exit3", describeRun (P.run "exit" [ "3" ] P.defaultRunOptions) )
        , ( "noshell", describeRun (P.run "sh" [ "-c", "echo out; echo err >&2; exit 3" ] noShell) )
        , ( "notfound-in-shell", describeRun (P.run "eco-no-such-program-p5" [] P.defaultRunOptions) )
        ]
