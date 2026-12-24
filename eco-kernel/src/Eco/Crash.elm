module Eco.Crash exposing (crash)

{-| Lets a program stop when it reaches a state it cannot recover from, and say
why it stopped.

@docs crash

-}

import Eco.Kernel.Crash


{-| Writes `str` to standard error, with a stack trace where one is available,
and ends the program with exit status 1. There is no result, so a call can stand
where a value of any type is expected.

Under JavaScript the program does not always end. In a Node worker thread
`crash` throws an error with `str` as its message, if it can tell that it is in
one, and otherwise ends only that worker. Where there is no `process` object to
exit, it logs the error and returns `undefined`, so the program goes on.

-}
crash : String -> a
crash str =
    Eco.Kernel.Crash.crash str
