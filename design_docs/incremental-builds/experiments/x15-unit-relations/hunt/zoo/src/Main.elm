module Main exposing (main)

import ShapeUse
import BankUse
import TreeUse
import TextUse
import JsonUse
import FunUse
import NumInt
import NumFloat
import BytUse
import GridUse
import PhanUse
import DupA
import DupB
import ParsUse
import StateUse
import ConstUse
import Hof
import Eqs
import BagUse
import Effects exposing (Eff(..))
import Platform
import Ports
import Task


type Msg
    = Start Int
    | Done (Result String Int)
    | Pair ( String, Maybe Float )


suites : List ( String, Int -> List String )
suites =
    [ ( "ShapeUse", ShapeUse.results )
    , ( "BankUse", BankUse.results )
    , ( "TreeUse", TreeUse.results )
    , ( "TextUse", TextUse.results )
    , ( "JsonUse", JsonUse.results )
    , ( "FunUse", FunUse.results )
    , ( "NumInt", NumInt.results )
    , ( "NumFloat", NumFloat.results )
    , ( "BytUse", BytUse.results )
    , ( "GridUse", GridUse.results )
    , ( "PhanUse", PhanUse.results )
    , ( "DupA", DupA.results )
    , ( "DupB", DupB.results )
    , ( "ParsUse", ParsUse.results )
    , ( "StateUse", StateUse.results )
    , ( "ConstUse", ConstUse.results )
    , ( "Hof", Hof.results )
    , ( "Eqs", Eqs.results )
    , ( "BagUse", BagUse.results )
    ]


render : Int -> String
render n =
    String.join "\n" (List.map (\( name, f ) -> name ++ ": " ++ String.join ";" (f n)) suites)


init : () -> ( Int, Cmd Msg )
init _ =
    ( 0, Task.perform Start (Task.succeed 3) )


update : Msg -> Int -> ( Int, Cmd Msg )
update msg model =
    case msg of
        Start n ->
            let
                _ =
                    Debug.log "R" (render n)
            in
            ( n, Effects.perform Done (Both (Later n) (Both (Later 90) (Fail "no"))) )

        Done r ->
            let
                _ =
                    Debug.log "D" r
            in
            ( model + 1, Cmd.none )

        Pair _ ->
            ( model, Ports.sendInt model )


subscriptions : Int -> Sub Msg
subscriptions n =
    if n < 0 then
        Sub.batch [ Ports.recvInt Start, Ports.recvPair Pair ]

    else
        Sub.none


main : Program () Int Msg
main =
    Platform.worker { init = init, update = update, subscriptions = subscriptions }
