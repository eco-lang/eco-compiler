module Main exposing (main)

import Elm.Kernel.String
import Lib exposing (Shape(..))


foo : Int -> Int -> Int
foo x =
    foo x


trimmed : String
trimmed =
    Lib.applyKernel Elm.Kernel.String.trim "a"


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
