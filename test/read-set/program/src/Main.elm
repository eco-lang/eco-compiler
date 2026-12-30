module Main exposing (main)

{-| The entry module of the program that `test/scripts/check-read-set.py` compiles. It uses each
definition of `Lib` at the types the script needs, directly or through another one. It is only
compiled: `foo` calls itself without end.
-}

import Elm.Kernel.String
import Lib exposing (Shape(..))


{-| The function that the lambda set of `Lib.apply`'s parameter names. An edit changes its
annotation to one with a single arrow, which `Lib.apply` reads although it does not name `foo`.
-}
foo : Int -> Int -> Int
foo x =
    foo x


{-| Passes a kernel as a function value, so that the lambda set in `Lib.applyKernel` names the
kernel.
-}
trimmed : String
trimmed =
    Lib.applyKernel Elm.Kernel.String.trim "a"


{-| The sum of the uses of `Lib`, which makes `main` need them.
-}
total : Int
total =
    Lib.apply foo 1
        + Lib.classy 1
        + String.length (Lib.trimDirect "b" ++ trimmed)
        + Lib.counted 1
        + Lib.onlyKey 1
        + Maybe.withDefault 0 (Lib.size (Dot 1))


main : Program () Int ()
main =
    Platform.worker
        { init = \_ -> ( total, Cmd.none )
        , update = \_ model -> ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
