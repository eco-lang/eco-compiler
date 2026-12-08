port module PortCustomEchoTest exposing (main)

{-| Custom types go out through a port and come back unchanged: a recursive one,
one holding `Bytes`, and an opaque package type (`Time.Posix`, whose constructor
`elm/time` does not expose).

Native ports pass values in the heap's own layout (plans/native-port-values.md),
so any custom type whose parts can cross may be a payload; Elm 0.19.1 and eco's
JS target reject custom types. The harness echo feeds every `echoOut` payload
back into `echoIn`.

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


type Tree
    = Leaf
    | Node Tree Int Tree


type Blob
    = Blob Bytes
    | Named String Bytes
    | Empty


type alias Payload =
    { tree : Tree
    , blobs : List Blob
    , at : Time.Posix
    }


port echoOut : Payload -> Cmd msg


port echoIn : (Payload -> msg) -> Sub msg


bytesOf : List Int -> Bytes
bytesOf ns =
    Encode.encode (Encode.sequence (List.map Encode.unsignedInt8 ns))


payload : Payload
payload =
    { tree = Node (Node Leaf 1 Leaf) 2 (Node Leaf 3 (Node Leaf 4 Leaf))
    , blobs = [ Blob (bytesOf [ 1, 2, 3 ]), Empty, Named "n" (bytesOf [ 9 ]) ]
    , at = Time.millisToPosix 1700000000000
    }


sum : Tree -> Int
sum tree =
    case tree of
        Leaf ->
            0

        Node l n r ->
            sum l + n + sum r


{-| A Blob with its bytes as their width.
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
