module Nl exposing (main)

{-| `nl`: number the lines read from stdin, one at a time with `Stream.readLine`.

    eco make src/Nl.elm --output=nl && printf 'one\ntwo\n' | ./nl
    or: printf 'one\ntwo\n' | eco run src/Nl.elm

It shows a loop written as a task that calls itself, and an end of input that arrives as an error:
`Stream.readLine` fails with `Stream.Closed` when there are no more lines.

-}

import Stream
import System
import Task exposing (Task)


{-| The program: one task that numbers the lines from 1.
-}
main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\env -> numberLines env 1)


{-| Prints the remaining lines of stdin with their numbers, counting from `n`, until stdin ends or
a read fails.
-}
numberLines : System.Environment -> Int -> Task Never ()
numberLines env n =
    nextLine env
        |> Task.andThen
            (\maybeLine ->
                case maybeLine of
                    Just line ->
                        Stream.logLine (String.padLeft 6 ' ' (String.fromInt n) ++ "  " ++ line) env.stdout
                            |> Task.andThen (\_ -> numberLines env (n + 1))

                    Nothing ->
                        Task.succeed ()
            )


{-| Reads the next line of stdin, or gives `Nothing` when there is none.

A read error also gives `Nothing`, once it has been reported on stderr and the exit status set to 1.

-}
nextLine : System.Environment -> Task Never (Maybe String)
nextLine env =
    Stream.readLine env.stdin
        |> Task.map Just
        |> Task.onError
            (\err ->
                case err of
                    Stream.Closed ->
                        Task.succeed Nothing

                    _ ->
                        Stream.logLine ("nl: " ++ Stream.errorToString err) env.stderr
                            |> Task.andThen (\_ -> System.setExitCode 1)
                            |> Task.map (\_ -> Nothing)
            )
