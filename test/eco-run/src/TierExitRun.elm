module TierExitRun exposing (main)

{-| A program for the tests that eco-run can exit while hot code is still being recompiled. It
folds a list whose length is its first argument, prints the sum, then ends by the arguments that
follow: `now <n>` exits with `n` at once through `System.exitWithCodeTask`, `set <n>` sets the exit
code and lets the program finish, `crash` crashes, and anything else finishes with status 0.
-}

import Stream
import System
import Task


{-| Mixes `x` into the checksum `acc`.
-}
step : Int -> Int -> Int
step x acc =
    modBy 1000003 (acc * 31 + x)


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            let
                args =
                    List.drop 1 env.args

                n =
                    List.head args |> Maybe.andThen String.toInt |> Maybe.withDefault 1000

                sum =
                    List.foldl step 7 (List.range 1 n)
            in
            Stream.logLine ("sum " ++ String.fromInt sum) env.stdout
                |> Task.andThen
                    (\_ ->
                        case List.drop 1 args of
                            [ "now", code ] ->
                                System.exitWithCodeTask (Maybe.withDefault 2 (String.toInt code))

                            [ "set", code ] ->
                                System.setExitCode (Maybe.withDefault 2 (String.toInt code))

                            [ "crash" ] ->
                                Debug.todo "TierExitRun crash"

                            _ ->
                                Task.succeed ()
                    )
        )
