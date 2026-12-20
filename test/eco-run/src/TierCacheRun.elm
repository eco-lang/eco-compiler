module TierCacheRun exposing (main)

{-| A program for the tier-1 cache cases of test/eco-run/run\_cache\_test.py
(plans/eco-run-tiering-07-cache.md): it computes a fixed result through a few functions (a list
fold, a string build, a record update), prints it, sleeps three seconds and prints `done`. The
sleep leaves the tier jobs and the cache's writer time before the exit; nothing is asserted about
how long anything took.
-}

import Process
import Stream
import System
import Task


type alias Acc =
    { sum : Int, count : Int, label : String }


step : Int -> Int -> Int
step x acc =
    modBy 1000003 (acc * 31 + x)


fold : Int -> Int
fold n =
    List.foldl step 7 (List.range 1 n)


build : Int -> String
build n =
    List.range 1 n
        |> List.map String.fromInt
        |> String.join "-"


bump : Int -> Acc -> Acc
bump x acc =
    { acc | sum = acc.sum + x, count = acc.count + 1 }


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
