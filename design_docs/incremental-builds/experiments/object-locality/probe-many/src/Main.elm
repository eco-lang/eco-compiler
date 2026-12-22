module Main exposing (main)

import ProbeA
import ProbeB
import ProbeC
import System
import Task
import ProbeMany


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


report : () -> ()
report () =
    let
        lines = ProbeA.run 3 ++ ProbeB.run 4 ++ ProbeC.run 5 ++ ProbeMany.run 6
        _ = Debug.log "probe" (List.length lines, String.length (String.concat lines))
        _ = List.map (Debug.log "line") (List.take 60 lines)
    in
    ()
