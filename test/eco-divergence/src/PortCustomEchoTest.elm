port module PortCustomEchoTest exposing (main)

{-| Custom types go out through a port and come back unchanged: a recursive one, one holding
`Bytes`, and `Time.Posix`, whose constructor `elm/time` does not expose.

On the typed path (native and JVM output) a port carries the Elm value itself, so a payload may be
a custom type; ports compiled to JavaScript reject it. The test harness sends each `echoOut`
payload back into `echoIn`.

The CHECK lines fix the whole tree, its sum and the time, and compare the tree and the time with
the ones sent. Of the `Bytes` they fix only the widths.

-}

-- DIVERGENCE: Elm 0.19.1 rejects custom-type port payloads with a PORT ERROR
-- CHECK: PortCustomEchoTest tree: Node (Node Leaf 1 Leaf) 2 (Node Leaf 3 (Node Leaf 4 Leaf))
-- CHECK: PortCustomEchoTest sum: 10
-- CHECK: PortCustomEchoTest blobs: "Blob 3,Empty,Named n 1"
-- CHECK: PortCustomEchoTest posix: 1700000000000
-- CHECK: PortCustomEchoTest same: True

import Bytes exposing (Bytes)
import Bytes.Encode as Encode
import Platform
import Time


{-| A recursive payload type.
-}
type Tree
    = Leaf
    | Node Tree Int Tree


{-| A payload type with `Bytes` in two of its constructors.
-}
type Blob
    = Blob Bytes
    | Named String Bytes
    | Empty


{-| The type both ports carry.
-}
type alias Payload =
    { tree : Tree
    , blobs : List Blob
    , at : Time.Posix
    }


{-| Sends a payload to the harness, which sends it back on `echoIn`.
-}
port echoOut : Payload -> Cmd msg


{-| Receives the payloads sent on `echoOut`.
-}
port echoIn : (Payload -> msg) -> Sub msg


{-| Encodes each number as one unsigned byte.
-}
bytesOf : List Int -> Bytes
bytesOf ns =
    Encode.encode (Encode.sequence (List.map Encode.unsignedInt8 ns))


{-| The payload sent. Its tree has four nodes, and its blobs use each constructor of `Blob` once.
-}
payload : Payload
payload =
    { tree = Node (Node Leaf 1 Leaf) 2 (Node Leaf 3 (Node Leaf 4 Leaf))
    , blobs = [ Blob (bytesOf [ 1, 2, 3 ]), Empty, Named "n" (bytesOf [ 9 ]) ]
    , at = Time.millisToPosix 1700000000000
    }


{-| Returns the sum of the numbers in a tree.
-}
sum : Tree -> Int
sum tree =
    case tree of
        Leaf ->
            0

        Node l n r ->
            sum l + n + sum r


{-| Returns the text of a blob, with the width of its bytes in place of the bytes.
-}
show : Blob -> String
show blob =
    case blob of
        Blob b ->
            "Blob " ++ String.fromInt (Bytes.width b)

        Named n b ->
            "Named " ++ n ++ " " ++ String.fromInt (Bytes.width b)

        Empty ->
            "Empty"


{-| A payload that has come back.
-}
type Msg
    = Got Payload


main : Program () () Msg
main =
    Platform.worker
        { init = \_ -> ( (), echoOut payload )
        , update =
            \(Got p) model ->
                let
                    _ =
                        Debug.log "PortCustomEchoTest tree" p.tree

                    _ =
                        Debug.log "PortCustomEchoTest sum" (sum p.tree)

                    _ =
                        Debug.log "PortCustomEchoTest blobs" (String.join "," (List.map show p.blobs))

                    _ =
                        Debug.log "PortCustomEchoTest posix" (Time.posixToMillis p.at)

                    _ =
                        Debug.log "PortCustomEchoTest same" (p.tree == payload.tree && p.at == payload.at)
                in
                ( model, Cmd.none )
        , subscriptions = \_ -> echoIn Got
        }
