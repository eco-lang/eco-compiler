module Main exposing (main)

import Lib
import UsersB
import UsersC
import System
import Task


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


report : () -> ()
report () =
    let
        xs = UsersB.run 3 ++ UsersC.run 3
        _ = Debug.log "e1" (xs, Lib.other1 4, Lib.other2 xs)
    in
    ()

