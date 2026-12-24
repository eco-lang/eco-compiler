module CrashOverAppliedHelper exposing (Id(..), crash)

{-| Helpers for `CrashOverAppliedTest`, in a module of their own so that its call of `crash` crosses
a module boundary.
-}

import Eco.Crash


{-| A wrapper with one constructor over one Int, which the compiler erases, so that natively an `Id`
is the raw Int.
-}
type Id
    = Id Int


{-| Ends the program through `Eco.Crash.crash`, with `str` as the message.
-}
crash : String -> a
crash str =
    Eco.Crash.crash str
