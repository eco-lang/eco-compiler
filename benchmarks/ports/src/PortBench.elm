port module PortBench exposing (main)

{-| A benchmark of passing values out of an Elm program and back in through ports, for several kinds
of value.

A _workload_ is one kind of value, and a _round trip_ is that value going out on one port and a
value of the same type coming back on another. The host starts a workload with `start`, and must
answer each value it is sent on the port that matches: `rowsOut` with `rowsIn`, and so on. The
program sends the same value on every round trip, and reports on `done` after the last. It does no
timing of its own; the host can time from `start` to `done`.

The workloads are `rows`, `doc`, `ascii`, `unicode`, `dag` and `blob`. The program makes the value
itself for the first five. For `blob` the host supplies it, by sending the bytes on `blobIn` once
after `start`. This first value is the _seed_, and is not counted as a round trip.

The value that comes back last is compared with the one sent, as `same` describes. The earlier ones
are not looked at.

-}

import Bytes exposing (Bytes)
import Json.Encode as Encode
import Platform


{-| One element of the `rows` workload.
-}
type alias Row =
    { id : Int, name : String, score : Float }


{-| One part of a `Doc`, with lists of three element types.
-}
type alias Section =
    { heading : String, values : List Int, weights : List Float, tags : List String }


{-| The value of the `doc` workload: records and lists nested in each other.
-}
type alias Doc =
    { title : String, sections : List Section }


{-| What the host asks for: a workload by name, and how many round trips to play.

At least one round trip is played, even when `rounds` is 0. Any name that is not one of the
program's own values is treated as `blob`, so the program then waits for a seed.

-}
type alias StartInfo =
    { workload : String, rounds : Int }


{-| Subscribes to the host's requests to start a workload.
-}
port start : (StartInfo -> msg) -> Sub msg


{-| Sends the `rows` value out. The host answers on `rowsIn`.
-}
port rowsOut : List Row -> Cmd msg


{-| Subscribes to the host's answers to `rowsOut`.
-}
port rowsIn : (List Row -> msg) -> Sub msg


{-| Sends the `doc` value out. The host answers on `docIn`.
-}
port docOut : Doc -> Cmd msg


{-| Subscribes to the host's answers to `docOut`.
-}
port docIn : (Doc -> msg) -> Sub msg


{-| Sends the `ascii` or `unicode` value out. The host answers on `textIn`.
-}
port textOut : String -> Cmd msg


{-| Subscribes to the host's answers to `textOut`.
-}
port textIn : (String -> msg) -> Sub msg


{-| Sends the `blob` value out. The host answers on `blobIn`.
-}
port blobOut : Bytes -> Cmd msg


{-| Subscribes to the seed of the `blob` workload, and then to the host's answers to `blobOut`.
-}
port blobIn : (Bytes -> msg) -> Sub msg


{-| Sends the `dag` value out. The host answers on `dagIn`.
-}
port dagOut : Encode.Value -> Cmd msg


{-| Subscribes to the host's answers to `dagOut`.
-}
port dagIn : (Encode.Value -> msg) -> Sub msg


{-| Reports that the last round trip is over. `rounds` is the number asked for, and `ok` is whether
the last value to come back matched the one sent.
-}
port done : { workload : String, rounds : Int, ok : Bool } -> Cmd msg


{-| A value that goes round, of whichever type the workload uses.

`Rows`, `DocP` and `Dag` hold the values of the workloads `rows`, `doc` and `dag`.

`Text` holds the value of either `ascii` or `unicode`.

`Blob` holds bytes that the host sent.

`Unseeded` means that there is no value yet, because the host has still to send the seed.

-}
type Payload
    = Rows (List Row)
    | DocP Doc
    | Text String
    | Blob Bytes
    | Dag Encode.Value
    | Unseeded


{-| The workload being played.

`rounds` is the number of round trips asked for, and `left` the number still to finish. `sent` is
the value that goes out on each of them.

-}
type alias Model =
    { workload : String, rounds : Int, left : Int, sent : Payload }


{-| A message from the host: a request to start, or a value.

`Start` begins a workload and replaces the one before it.

`GotRows`, `GotDoc`, `GotText` and `GotDag` each carry a value that has come back.

`GotBlob` carries the seed when there is no value to send yet, and otherwise a value that has come
back.

-}
type Msg
    = Start StartInfo
    | GotRows (List Row)
    | GotDoc Doc
    | GotText String
    | GotBlob Bytes
    | GotDag Encode.Value


{-| The value of the `rows` workload: a long list of small records.
-}
rows : List Row
rows =
    List.map (\i -> { id = i, name = "row" ++ String.fromInt i, score = toFloat i * 0.5 }) (List.range 1 100000)


{-| The value of the `doc` workload. The lists inside its 50 sections hold 1,000 numbers and strings
between them.
-}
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


{-| The value of the `ascii` workload: 1,048,576 ASCII characters.
-}
asciiText : String
asciiText =
    String.repeat (1024 * 16) "abcdefghijklmnopqrstuvwxyz012345abcdefghijklmnopqrstuvwxyz012345"


{-| The value of the `unicode` workload. The four characters it repeats take two, three, four and
one bytes in UTF-8.
-}
unicodeText : String
unicodeText =
    String.repeat (1024 * 64) "é漢🙂z"


{-| The value of the `dag` workload: 20 levels of JSON arrays, each holding the level below twice.

It is made from one value per level, but written out as text it holds 2^20 numbers.

-}
dag : Encode.Value
dag =
    List.foldl (\_ v -> Encode.list identity [ v, v ]) (Encode.int 1) (List.range 1 20)


{-| Returns the value of the named workload, or `Unseeded` for any other name, `blob` included.
-}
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


{-| Sends a value out on the port for its type. `Unseeded` sends nothing.
-}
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


{-| Tells whether two values match.

Two blobs match when they have the same width, whatever their bytes. Two JSON values match when they
are written as the same text. The others are compared with `==`, and values of different kinds do
not match.

-}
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


{-| A program with no output of its own, which waits for the host to start a workload.
-}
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


{-| Starts a workload, takes in the seed of a blob, or finishes a round trip.
-}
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


{-| Finishes a round trip with the value that came back. Sends the workload's value out again if
there are round trips left, and otherwise compares `got` with it and reports on `done`.
-}
back : Payload -> Model -> ( Model, Cmd Msg )
back got model =
    if model.left > 1 then
        ( { model | left = model.left - 1 }, send model.sent )

    else
        ( { model | left = 0 }, done { workload = model.workload, rounds = model.rounds, ok = same model.sent got } )
