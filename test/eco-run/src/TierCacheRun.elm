module TierCacheRun exposing (main)

{-| A program for the tests of eco-run's object cache in test/eco-run/run\_cache\_test.py that
involve tiering, which is the recompilation of hot code at a higher optimization level while the
program runs. It prints a fixed result computed by a list fold, a string build and a record update,
sleeps for three seconds and prints `done`. The sleep gives the recompilations, and the thread that
writes the cache, time to finish before the exit. How long anything took is not checked.
-}

import Process
import Stream
import System
import Task


{-| The accumulator of `record`. `label` is never changed by the fold.
-}
type alias Acc =
    { sum : Int, count : Int, label : String }


{-| Mixes `x` into the checksum `acc`.
-}
step : Int -> Int -> Int
step x acc =
    modBy 1000003 (acc * 31 + x)


{-| Returns a checksum of the numbers 1 to `n`.
-}
fold : Int -> Int
fold n =
    List.foldl step 7 (List.range 1 n)


{-| Returns the numbers 1 to `n` as text, joined by hyphens.
-}
build : Int -> String
build n =
    List.range 1 n
        |> List.map String.fromInt
        |> String.join "-"


{-| Adds `x` to the sum and one to the count, by a record update.
-}
bump : Int -> Acc -> Acc
bump x acc =
    { acc | sum = acc.sum + x, count = acc.count + 1 }


{-| Returns the sum and the count of the numbers 1 to `n`, by a fold over a record.
-}
record : Int -> Acc
record n =
    List.foldl bump { sum = 0, count = 0, label = "acc" } (List.range 1 n)


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            let
                r =
                    record 2000

                line =
                    String.fromInt (fold 20000)
                        ++ " "
                        ++ String.fromInt (String.length (build 300))
                        ++ " "
                        ++ r.label
                        ++ String.fromInt r.sum
                        ++ "/"
                        ++ String.fromInt r.count
            in
            Stream.logLine line env.stdout
                |> Task.andThen (\_ -> Process.sleep 3000)
                |> Task.andThen (\_ -> Stream.logLine "done" env.stdout)
        )
