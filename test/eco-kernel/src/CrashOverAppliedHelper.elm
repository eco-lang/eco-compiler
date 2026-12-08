module CrashOverAppliedHelper exposing (Id(..), crash)

{-| Helpers for CrashOverAppliedTest: a crash forwarding to the kernel, in its own module as the compiler's
`System.Crash` is, and an erased wrapper over Int, as the compiler's `MVarId` is.
-}

import Eco.Crash


type Id
    = Id Int


crash : String -> a
crash str =
    Eco.Crash.crash str
