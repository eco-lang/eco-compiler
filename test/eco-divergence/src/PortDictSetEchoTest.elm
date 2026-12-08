port module PortDictSetEchoTest exposing (main)

{-| `Dict` and `Set` values keyed by `String`, `Int` and tuples go out through a
port and come back unchanged.

Native ports pass the trees themselves (plans/native-port-values.md); a host sees
them through cursors and builds them from unsorted entries. Elm 0.19.1 and eco's
JS target reject these payload types. The harness echo feeds every `echoOut`
payload back into `echoIn`.

-}

-- DIVERGENCE: Elm 0.19.1 rejects Dict and Set port payloads with a PORT ERROR
-- CHECK: PortDictSetEchoTest byName: Dict.fromList [("a",1),("b",2),("c",3)]
-- CHECK: PortDictSetEchoTest byId: Dict.fromList [(-5,"minus"),(7,"seven"),(100,"hundred")]
-- CHECK: PortDictSetEchoTest byPair: Dict.fromList [((1,"x"),True),((1,"y"),False),((2,"x"),True)]
-- CHECK: PortDictSetEchoTest ints: Set.fromList [1,2,3,10]
-- CHECK: PortDictSetEchoTest pairs: Set.fromList [("a",2),("b",1)]
-- CHECK: PortDictSetEchoTest same: True

import Dict exposing (Dict)
import Platform
import Set exposing (Set)


type alias Tables =
    { byName : Dict String Int
    , byId : Dict Int String
    , byPair : Dict ( Int, String ) Bool
    , ints : Set Int
    , pairs : Set ( String, Int )
    }


port echoOut : Tables -> Cmd msg


port echoIn : (Tables -> msg) -> Sub msg


tables : Tables
tables =
    { byName = Dict.fromList [ ( "c", 3 ), ( "a", 1 ), ( "b", 2 ) ]
    , byId = Dict.fromList [ ( 100, "hundred" ), ( -5, "minus" ), ( 7, "seven" ) ]
    , byPair = Dict.fromList [ ( ( 2, "x" ), True ), ( ( 1, "y" ), False ), ( ( 1, "x" ), True ) ]
    , ints = Set.fromList [ 10, 3, 1, 2, 3 ]
    , pairs = Set.fromList [ ( "b", 1 ), ( "a", 2 ) ]
    }


type Msg
    = Got Tables


main : Program () () Msg
main =
    Platform.worker
        { init = \_ -> ( (), echoOut tables )
        , update =
            \(Got t) model ->
                let
                    _ =
                        Debug.log "PortDictSetEchoTest byName" t.byName

                    _ =
                        Debug.log "PortDictSetEchoTest byId" t.byId

                    _ =
                        Debug.log "PortDictSetEchoTest byPair" t.byPair

                    _ =
                        Debug.log "PortDictSetEchoTest ints" t.ints

                    _ =
                        Debug.log "PortDictSetEchoTest pairs" t.pairs

                    _ =
                        Debug.log "PortDictSetEchoTest same" (t == tables)
                in
                ( model, Cmd.none )
        , subscriptions = \_ -> echoIn Got
        }
