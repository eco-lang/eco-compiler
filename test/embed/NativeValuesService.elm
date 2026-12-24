port module NativeValuesService exposing (main)

{-| The program that `native_values_host.js` drives, to check the port payload types that only
native ports carry: `Char`, custom types, `Dict`, `Set`, `Dynamic`, and `Bytes` inside a record. The
JS backend rejects these types, so `run-node-addon-tests.sh` builds the program as a Node addon
only. It is a fixture and not an end-to-end test: it never ends on its own.

At start it sends one value of each type out (`charOut`, `shapeOut`, `treeOut`, `dictOut`, `setOut`,
`dynOut`, `frameOut`), so that the host sees how values it did not send are represented. After that
it sends each value that arrives on a port `tIn` back out on the matching `tOut`.

-}

import Bytes exposing (Bytes)
import Bytes.Encode as Encode
import Dict exposing (Dict)
import Dynamic exposing (Dynamic)
import Platform
import Set exposing (Set)


{-| A custom type with constructors of no, one and two arguments.
-}
type Shape
    = Circle Float
    | Rect Int Int
    | Empty


{-| A recursive custom type.
-}
type Tree
    = Leaf
    | Node Tree Int Tree


{-| A record with `Bytes` as a field and inside a list.
-}
type alias Frame =
    { name : String
    , data : Bytes
    , parts : List Bytes
    }


{-| Receives a character, which `charOut` sends back.
-}
port charIn : (Char -> msg) -> Sub msg


{-| Sends a character to the host.
-}
port charOut : Char -> Cmd msg


{-| Receives a `Shape`, which `shapeOut` sends back.
-}
port shapeIn : (Shape -> msg) -> Sub msg


{-| Sends a `Shape` to the host.
-}
port shapeOut : Shape -> Cmd msg


{-| Receives a `Tree`, which `treeOut` sends back.
-}
port treeIn : (Tree -> msg) -> Sub msg


{-| Sends a `Tree` to the host.
-}
port treeOut : Tree -> Cmd msg


{-| Receives a `Dict`, which `dictOut` sends back.
-}
port dictIn : (Dict String Int -> msg) -> Sub msg


{-| Sends a `Dict` to the host.
-}
port dictOut : Dict String Int -> Cmd msg


{-| Receives a `Set`, which `setOut` sends back.
-}
port setIn : (Set Int -> msg) -> Sub msg


{-| Sends a `Set` to the host.
-}
port setOut : Set Int -> Cmd msg


{-| Receives a `Dynamic`, which `dynOut` sends back.
-}
port dynIn : (Dynamic -> msg) -> Sub msg


{-| Sends a `Dynamic` to the host.
-}
port dynOut : Dynamic -> Cmd msg


{-| Receives a `Frame`, which `frameOut` sends back.
-}
port frameIn : (Frame -> msg) -> Sub msg


{-| Sends a `Frame` to the host.
-}
port frameOut : Frame -> Cmd msg


{-| The arrival of a value on one of the incoming ports.
-}
type Msg
    = GotChar Char
    | GotShape Shape
    | GotTree Tree
    | GotDict (Dict String Int)
    | GotSet (Set Int)
    | GotDyn Dynamic
    | GotFrame Frame


{-| Returns the bytes with the given values, one byte per number.
-}
bytesOf : List Int -> Bytes
bytesOf ns =
    Encode.encode (Encode.sequence (List.map Encode.unsignedInt8 ns))


{-| Sends one value of each type. The `Dict` and the `Set` are built from keys out of order, and one
of the `Bytes` is empty.
-}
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


{-| Sends the value that arrived back out on the port of its type.
-}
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
