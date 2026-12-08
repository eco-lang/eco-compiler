port module NativeValuesService exposing (main)

{-| The program `native_values_host.js` drives: the port payload types only native ports carry
(plans/native-port-values.md, decision 10), built as a Node addon only (run-node-addon-tests.sh),
since the JS backend rejects them. It is a fixture, not an E2E test: it never ends on its own.

At start it sends one value of each type out (`charOut`, `shapeOut`, `treeOut`, `dictOut`,
`setOut`, `dynOut`, `frameOut`), so that the host sees the conventions for values it did not send.
After that it sends every value that arrives on `tIn` back out on `tOut`.

-}

import Bytes exposing (Bytes)
import Bytes.Encode as Encode
import Dict exposing (Dict)
import Dynamic exposing (Dynamic)
import Platform
import Set exposing (Set)


type Shape
    = Circle Float
    | Rect Int Int
    | Empty


type Tree
    = Leaf
    | Node Tree Int Tree


type alias Frame =
    { name : String
    , data : Bytes
    , parts : List Bytes
    }


port charIn : (Char -> msg) -> Sub msg


port charOut : Char -> Cmd msg


port shapeIn : (Shape -> msg) -> Sub msg


port shapeOut : Shape -> Cmd msg


port treeIn : (Tree -> msg) -> Sub msg


port treeOut : Tree -> Cmd msg


port dictIn : (Dict String Int -> msg) -> Sub msg


port dictOut : Dict String Int -> Cmd msg


port setIn : (Set Int -> msg) -> Sub msg


port setOut : Set Int -> Cmd msg


port dynIn : (Dynamic -> msg) -> Sub msg


port dynOut : Dynamic -> Cmd msg


port frameIn : (Frame -> msg) -> Sub msg


port frameOut : Frame -> Cmd msg


type Msg
    = GotChar Char
    | GotShape Shape
    | GotTree Tree
    | GotDict (Dict String Int)
    | GotSet (Set Int)
    | GotDyn Dynamic
    | GotFrame Frame


bytesOf : List Int -> Bytes
bytesOf ns =
    Encode.encode (Encode.sequence (List.map Encode.unsignedInt8 ns))


init : () -> ( (), Cmd Msg )
init _ =
    ( ()
    , Cmd.batch
        [ charOut 'é'
        , shapeOut (Rect 2 3)
        , treeOut (Node (Node Leaf 1 Leaf) 2 Leaf)
        , dictOut (Dict.fromList [ ( "b", 2 ), ( "a", 1 ) ])
        , setOut (Set.fromList [ 3, 1, 2 ])
        , dynOut (Dynamic.from [ 1, 2, 3 ])
        , frameOut { name = "f", data = bytesOf [ 1, 2, 3 ], parts = [ bytesOf [], bytesOf [ 255 ] ] }
        ]
    )


update : Msg -> () -> ( (), Cmd Msg )
update msg model =
    case msg of
        GotChar c ->
            ( model, charOut c )

        GotShape s ->
            ( model, shapeOut s )

        GotTree t ->
            ( model, treeOut t )

        GotDict d ->
            ( model, dictOut d )

        GotSet s ->
            ( model, setOut s )

        GotDyn d ->
            ( model, dynOut d )

        GotFrame f ->
            ( model, frameOut f )


main : Program () () Msg
main =
    Platform.worker
        { init = init
        , update = update
        , subscriptions =
            \_ ->
                Sub.batch
                    [ charIn GotChar
                    , shapeIn GotShape
                    , treeIn GotTree
                    , dictIn GotDict
                    , setIn GotSet
                    , dynIn GotDyn
                    , frameIn GotFrame
                    ]
        }
