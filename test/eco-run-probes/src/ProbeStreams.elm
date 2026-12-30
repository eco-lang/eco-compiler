module ProbeStreams exposing (main)

{-| Process probe for test/scripts/check-eco-run-process.sh: writes one line to each stream,
then counts the lines of stdin.
-}

import Bytes exposing (Bytes)
import Stream
import System
import Task exposing (Task)


{-| Returns `n` plus the number of lines read from `input` until a read fails, as it does at the
end.
-}
countLines : Stream.Readable Bytes -> Int -> Task x Int
countLines input n =
    Stream.readLine input
        |> Task.map (\_ -> True)
        |> Task.onError (\_ -> Task.succeed False)
        |> Task.andThen
            (\more ->
                if more then
                    countLines input (n + 1)

                else
                    Task.succeed n
            )


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            Stream.logLine "out: to-stdout" env.stdout
                |> Task.andThen (\_ -> Stream.logLine "err: to-stderr" env.stderr)
                |> Task.andThen (\_ -> countLines env.stdin 0)
                |> Task.andThen (\n -> Stream.logLine ("stdin lines: " ++ String.fromInt n) env.stdout)
        )
