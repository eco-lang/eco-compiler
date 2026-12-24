port module PortDictSetEchoTest exposing (main)

{-| `Dict` and `Set` values keyed by `String`, `Int` and tuples go out through a port and come
back unchanged. On the typed path (native and JVM output) a port carries the Elm value itself, so
a payload may hold them; ports compiled to JavaScript reject both types.

The test harness sends each `echoOut` payload back into `echoIn`. The CHECK lines fix the entries
of each table and compare the whole record with the one sent.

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


{-| The payload: three `Dict`s and two `Set`s, with a tuple key in one of each.
-}
type alias Tables =
    { byName : Dict String Int
    , byId : Dict Int String
    , byPair : Dict ( Int, String ) Bool
    , ints : Set Int
    , pairs : Set ( String, Int )
    }


{-| Sends a payload to the harness, which sends it back on `echoIn`.
-}
port echoOut : Tables -> Cmd msg


{-| Receives the payloads sent on `echoOut`.
-}
port echoIn : (Tables -> msg) -> Sub msg


{-| The payload sent. The entries are given out of order, and `ints` is given a duplicate.
-}
tables : Tables
tables =
    { byName = Dict.fromList [ ( "c", 3 ), ( "a", 1 ), ( "b", 2 ) ]
    , byId = Dict.fromList [ ( 100, "hundred" ), ( -5, "minus" ), ( 7, "seven" ) ]
    , byPair = Dict.fromList [ ( ( 2, "x" ), True ), ( ( 1, "y" ), False ), ( ( 1, "x" ), True ) ]
    , ints = Set.fromList [ 10, 3, 1, 2, 3 ]
    , pairs = Set.fromList [ ( "b", 1 ), ( "a", 2 ) ]
    }


{-| A payload that has come back.
-}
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
