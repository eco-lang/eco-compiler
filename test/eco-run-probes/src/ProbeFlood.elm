module ProbeFlood exposing (main)

{-| Process probe for test/scripts/check-eco-run-process.sh: writes `line <i>` for i = 1 to
1,000,000 with `Stream.writeLine`, which reports a failed write (`logLine` would swallow it).
On the first failure it logs `write failed: <error>` to stderr and ends with exit code 3; when
every write succeeds it ends with 0, which the closed-pipe scenario reports as a failure.
-}

import Bytes exposing (Bytes)
import Stream
import System
import Task exposing (Task)


{-| Writes the lines from `line <i>` up to `line 1000000`, and fails at the first failed write.
-}
flood : Stream.Writable Bytes -> Int -> Task Stream.Error ()
flood out i =
    if i > 1000000 then
        Task.succeed ()

    else
        Stream.writeLine ("line " ++ String.fromInt i) out
            |> Task.andThen (\_ -> flood out (i + 1))


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            flood env.stdout 1
                |> Task.onError
                    (\err ->
                        Stream.logLine ("write failed: " ++ Stream.errorToString err) env.stderr
                            |> Task.andThen (\_ -> System.setExitCode 3)
                    )
        )
