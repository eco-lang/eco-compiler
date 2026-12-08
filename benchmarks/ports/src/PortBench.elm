port module PortBench exposing (main)

{-| The port benchmark of plans/native-port-values.md, step 0.

The host starts a workload with `start`. The program builds the workload's value once, then plays
`rounds` round trips: it sends the value out on the workload's outgoing port, and the host sends a
value of the same type back on its incoming port (echoed, or read and rebuilt, as the host chooses).
After the last round trip the program compares what came back with what it sent and reports on
`done`. `blob` is seeded by the host: its value comes in on `blobIn` first.

The host times each workload from `start` to `done`.

-}

import Bytes exposing (Bytes)
import Json.Encode as Encode
import Platform


type alias Row =
    { id : Int, name : String, score : Float }


type alias Section =
    { heading : String, values : List Int, weights : List Float, tags : List String }


type alias Doc =
    { title : String, sections : List Section }


type alias StartInfo =
    { workload : String, rounds : Int }


port start : (StartInfo -> msg) -> Sub msg


port rowsOut : List Row -> Cmd msg


port rowsIn : (List Row -> msg) -> Sub msg


port docOut : Doc -> Cmd msg


port docIn : (Doc -> msg) -> Sub msg


port textOut : String -> Cmd msg


port textIn : (String -> msg) -> Sub msg


port blobOut : Bytes -> Cmd msg


port blobIn : (Bytes -> msg) -> Sub msg


port dagOut : Encode.Value -> Cmd msg


port dagIn : (Encode.Value -> msg) -> Sub msg


port done : { workload : String, rounds : Int, ok : Bool } -> Cmd msg


type Payload
    = Rows (List Row)
    | DocP Doc
    | Text String
    | Blob Bytes
    | Dag Encode.Value
    | Unseeded


type alias Model =
    { workload : String, rounds : Int, left : Int, sent : Payload }


type Msg
    = Start StartInfo
    | GotRows (List Row)
    | GotDoc Doc
    | GotText String
    | GotBlob Bytes
    | GotDag Encode.Value


rows : List Row
rows =
    List.map (\i -> { id = i, name = "row" ++ String.fromInt i, score = toFloat i * 0.5 }) (List.range 1 100000)


doc : Doc
doc =
    { title = "a document of 1,000 leaves"
    , sections =
        List.map
            (\s ->
                { heading = "section " ++ String.fromInt s
                , values = List.range (s * 10) (s * 10 + 9)
                , weights = List.map (\w -> toFloat w * 0.25) (List.range 1 5)
                , tags = List.map (\t -> "tag" ++ String.fromInt (s * t)) (List.range 1 5)
                }
            )
            (List.range 1 50)
    }


asciiText : String
asciiText =
    String.repeat (1024 * 16) "abcdefghijklmnopqrstuvwxyz012345abcdefghijklmnopqrstuvwxyz012345"


unicodeText : String
unicodeText =
    String.repeat (1024 * 64) "é漢🙂z"


dag : Encode.Value
dag =
    List.foldl (\_ v -> Encode.list identity [ v, v ]) (Encode.int 1) (List.range 1 20)


payloadFor : String -> Payload
payloadFor workload =
    case workload of
        "rows" ->
            Rows rows

        "doc" ->
            DocP doc

        "ascii" ->
            Text asciiText

        "unicode" ->
            Text unicodeText

        "dag" ->
            Dag dag

        _ ->
            Unseeded


send : Payload -> Cmd Msg
send payload =
    case payload of
        Rows v ->
            rowsOut v

        DocP v ->
            docOut v

        Text v ->
            textOut v

        Blob v ->
            blobOut v

        Dag v ->
            dagOut v

        Unseeded ->
            Cmd.none


same : Payload -> Payload -> Bool
same a b =
    case ( a, b ) of
        ( Rows x, Rows y ) ->
            x == y

        ( DocP x, DocP y ) ->
            x == y

        ( Text x, Text y ) ->
            x == y

        ( Blob x, Blob y ) ->
            Bytes.width x == Bytes.width y

        ( Dag x, Dag y ) ->
            Encode.encode 0 x == Encode.encode 0 y

        _ ->
            False


main : Program () Model Msg
main =
    Platform.worker
        { init = \() -> ( { workload = "", rounds = 0, left = 0, sent = Unseeded }, Cmd.none )
        , update = update
        , subscriptions =
            \_ ->
                Sub.batch
                    [ start Start
                    , rowsIn GotRows
                    , docIn GotDoc
                    , textIn GotText
                    , blobIn GotBlob
                    , dagIn GotDag
                    ]
        }


update : Msg -> Model -> ( Model, Cmd Msg )
update msg model =
    case msg of
        Start s ->
            let
                payload =
                    payloadFor s.workload
            in
            ( { workload = s.workload, rounds = s.rounds, left = s.rounds, sent = payload }, send payload )

        GotRows v ->
            back (Rows v) model

        GotDoc v ->
            back (DocP v) model

        GotText v ->
            back (Text v) model

        GotDag v ->
            back (Dag v) model

        GotBlob v ->
            case model.sent of
                Unseeded ->
                    -- The host's seed: from here on, the blob goes round like any other value.
                    ( { model | sent = Blob v }, blobOut v )

                _ ->
                    back (Blob v) model


back : Payload -> Model -> ( Model, Cmd Msg )
back got model =
    if model.left > 1 then
        ( { model | left = model.left - 1 }, send model.sent )

    else
        ( { model | left = 0 }, done { workload = model.workload, rounds = model.rounds, ok = same model.sent got } )
