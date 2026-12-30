module ProcessRunLargeOutputTest exposing (main)

{-| A pipe holds a limited amount, so a child that writes more than that blocks until somebody
reads. `ChildProcess.run` must therefore read both of the child's pipes while the child runs. If it
did not, the child here would hang in its write until the 20 second limit ended the run, and the
line would report a failed run with `bytes: 0`. The thread that reads the pipes is the collector
(`startCollector` in system-kernel/src/eco-system/ChildProcess/ChildProcess.cpp).

The child writes 200,000 bytes to standard output and 4 to standard error, and the check is that
both arrive whole and the run succeeds.

The collector has separate code for Windows, where a pipe cannot be polled and two threads make
blocking reads. A run that reads nothing must close its ends of the pipes, or each run leaks two
descriptors; that is not tested. The fault this test is written for is one of the Windows collector,
so on POSIX the test guards only the POSIX collector, and the Windows code is checked only when the
test runs on a Windows host.

-}

-- CHECK: bytes: 200000 stderr: 4 result: ok
-- EXIT: 0

import Bytes
import ChildProcess as P
import Stream
import System exposing (Platform(..))
import Task


{-| Returns a program and its arguments that write 200,000 bytes to standard output and 4 to
standard error: `powershell` on Windows and `sh` elsewhere.
-}
command : Platform -> ( String, List String )
command platform =
    case platform of
        Win32 ->
            ( "powershell"
            , [ "-NoProfile", "-Command", "[Console]::Out.Write('x' * 200000); [Console]::Error.Write('err' + [char]10)" ]
            )

        _ ->
            ( "sh", [ "-c", "head -c 200000 /dev/zero; echo err >&2" ] )


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            let
                ( program, args ) =
                    command env.platform
            in
            P.run program
                args
                { shell = P.NoShell
                , workingDirectory = P.InheritWorkingDirectory
                , environmentVariables = P.InheritEnvironmentVariables
                , maximumBytesWrittenToStreams = 0
                , runDuration = P.Milliseconds 20000
                }
                |> Task.map
                    (\r ->
                        "bytes: "
                            ++ String.fromInt (Bytes.width r.stdout)
                            ++ " stderr: "
                            ++ String.fromInt (Bytes.width r.stderr)
                            ++ " result: ok"
                    )
                |> Task.onError
                    (\err ->
                        Task.succeed <|
                            case err of
                                P.InitError _ ->
                                    "bytes: 0 result: InitError"

                                P.ProgramError e ->
                                    "bytes: "
                                        ++ String.fromInt (Bytes.width e.stdout)
                                        ++ " stderr: "
                                        ++ String.fromInt (Bytes.width e.stderr)
                                        ++ " result: ProgramError "
                                        ++ String.fromInt e.exitCode
                    )
                |> Task.andThen (\line -> Stream.logLine line env.stdout)
        )
