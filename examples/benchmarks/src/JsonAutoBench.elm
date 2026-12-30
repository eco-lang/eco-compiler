module JsonAutoBench exposing (decodeHandwritten, decodeText, encodeHandwritten, encodeText, roundTrip)

{-| Times `Json.Auto` against handwritten JSON code on the same 20,000 rows. `Json.Auto`, from
eco/experimental, turns a value of almost any type into a `Json.Encode.Value` and back without an
encoder or a decoder written for that type. It does not work in a JavaScript build, and neither do
the workloads here that use it.

The rows hold the same data as the JSON text `DirectCallKernels.rowsJson`.

  - `roundTrip` (ja-roundtrip): `Json.Auto.encode`, then `Json.Auto.decoder` on the `Value` it gave,
    without going through text.
  - `encodeText` (ja-encode-text) and `encodeHandwritten` (ja-encode-handwritten): the rows written
    as JSON text, from the `Value` of `Json.Auto.encode` and from that of a handwritten encoder.
  - `decodeText` (ja-decode-text): the JSON text decoded with `Json.Auto.decoder`.
    `JsonPhases.rowsDecode` decodes it with a handwritten decoder.
  - `decodeHandwritten` (ja-decode-handwritten): the `Value` of `Json.Auto.encode` decoded with a
    handwritten decoder. `JsonPhases.rowsDecodeValue` does the same with a `Value` parsed from text.

A workload takes a number of rounds and returns whether its checks passed. It stops at the first
round that fails.

-}

import DirectCallKernels exposing (rowCount, rowDecoder, rowsJson, triangle)
import Json.Auto
import Json.Decode as Decode
import Json.Encode as Encode


{-| One row, with the fields that `DirectCallKernels.rowDecoder` decodes.
-}
type alias Row =
    { id : Int, name : String, score : Float, active : Bool, tag : String }


{-| The `rowCount` rows that the workloads encode. The `id` of a row is its position, with 0
for the first.
-}
rows : List Row
rows =
    List.map
        (\i ->
            { id = i
            , name = "r" ++ String.fromInt i
            , score = toFloat (modBy 100 i) + 0.5
            , active = modBy 2 i == 0
            , tag = "t"
            }
        )
        (List.range 0 (rowCount - 1))


{-| Returns the sum of the ids. For `rows` it is `triangle rowCount`.
-}
idSum : List Row -> Int
idSum =
    List.foldl (\r acc -> acc + r.id) 0


{-| Decodes a `Value` to rows with `Json.Auto.decoder`.
-}
decodeRows : Encode.Value -> Result Decode.Error (List Row)
decodeRows v =
    Decode.decodeValue Json.Auto.decoder v


{-| Decodes JSON text to rows with `Json.Auto.decoder`.
-}
decodeRowsText : String -> Result Decode.Error (List Row)
decodeRowsText s =
    Decode.decodeString Json.Auto.decoder s


{-| Encodes `rows` with `Json.Auto.encode` and decodes the result with `Json.Auto.decoder`, once and
then `size` times more.

The first round trip is checked by the sum of the ids. The others are checked by their first row
only: a `Value` decoded at the type it was encoded from comes back without being converted, so
adding up the ids would cost more than the round trip.

-}
roundTrip : Int -> Bool
roundTrip size =
    (Result.map idSum (decodeRows (Json.Auto.encode rows)) == Ok (triangle rowCount))
        && List.all (\_ -> Result.map List.head (decodeRows (Json.Auto.encode rows)) == Ok (List.head rows))
            (List.range 1 size)


{-| Writes `rows` as JSON text `size` times, through `Json.Auto.encode`. It checks only that the
text has more than 40 characters per row.
-}
encodeText : Int -> Bool
encodeText size =
    List.all (\_ -> String.length (Encode.encode 0 (Json.Auto.encode rows)) > rowCount * 40) (List.range 1 size)


{-| Encodes one row by hand, with the fields in alphabetical order, which is the order `Json.Auto`
puts them in.
-}
encodeRow : Row -> Encode.Value
encodeRow r =
    Encode.object
        [ ( "active", Encode.bool r.active )
        , ( "id", Encode.int r.id )
        , ( "name", Encode.string r.name )
        , ( "score", Encode.float r.score )
        , ( "tag", Encode.string r.tag )
        ]


{-| Writes `rows` as JSON text `size` times, through `encodeRow`. It checks only that the text has
more than 40 characters per row.
-}
encodeHandwritten : Int -> Bool
encodeHandwritten size =
    List.all (\_ -> String.length (Encode.encode 0 (Encode.list encodeRow rows)) > rowCount * 40) (List.range 1 size)


{-| Decodes `rowsJson` with `Json.Auto.decoder` `size` times, and checks the sum of the ids each
time.
-}
decodeText : Int -> Bool
decodeText size =
    List.all (\_ -> Result.map idSum (decodeRowsText rowsJson) == Ok (triangle rowCount)) (List.range 1 size)


{-| Encodes `rows` once with `Json.Auto.encode`, decodes the result with `rowDecoder` `size` times,
and checks the sum of the ids each time.
-}
decodeHandwritten : Int -> Bool
decodeHandwritten size =
    let
        view =
            Json.Auto.encode rows
    in
    List.all
        (\_ -> Result.map (List.foldl (\r acc -> acc + r.id) 0) (Decode.decodeValue (Decode.list rowDecoder) view) == Ok (triangle rowCount))
        (List.range 1 size)
