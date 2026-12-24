module JsonPhases exposing (coordBuild, coordDecode, coordDecodeValue, coordEncode, coordParse, rowsDecode, rowsDecodeValue, rowsField, rowsParse)

{-| Splits two JSON workloads into phases, so that the cost of a phase can be found by subtracting
one time from another. `JsonCoords.bench` and `DirectCallKernels.benchJsonListMap5` time several
steps as one figure. The workloads here do some of those steps each.

Five work on the document of `JsonCoords`, with `n` coordinate objects. Each builds what it needs
from the start, so a later phase includes the earlier ones it depends on:

  - `coordBuild` (jp-coord-build): builds the coordinate objects.
  - `coordEncode` (jp-coord-encode): builds the document and writes it as text.
  - `coordParse` (jp-coord-parse): the same, then parses the text to a `Value`.
  - `coordDecode` (jp-coord-decode): as `coordEncode`, then decodes the text to points.
  - `coordDecodeValue` (jp-coord-decode-value): builds the document and decodes it to points, with
    no text in between.

The time of `coordParse` less that of `coordEncode`, for example, is about the time of parsing.

Four work on the rows of `DirectCallKernels.rowsJson`, a text that the rounds share, and take a
number of rounds. They stop at the first round that fails its check:

  - `rowsParse` (jr-rows-parse): parses the text to a `Value`.
  - `rowsDecode` (jr-rows-decode): decodes the text to records.
  - `rowsDecodeValue` (jr-rows-decode-value): decodes the parsed `Value` to records.
  - `rowsField` (jr-rows-field): decodes one field of each row of the parsed `Value`.

A workload returns whether its check passed. The checks of building, encoding and parsing are weak:
they look at a length, or at whether parsing succeeded.

-}

import DirectCallKernels exposing (rowCount, rowDecoder, rowsJson, triangle)
import Json.Decode as Decode
import Json.Encode as Encode
import JsonCoords


{-| Builds the document with the coordinate objects for `0 .. n-1`, as `JsonCoords.document` does
before it writes the text.
-}
documentValue : Int -> Encode.Value
documentValue n =
    Encode.object
        [ ( "coordinates", Encode.list JsonCoords.encodeCoordinate (List.range 0 (n - 1)) )
        , ( "info", Encode.string "some info" )
        ]


{-| Returns whether the result is an `Ok`.
-}
isOk : Result e a -> Bool
isOk r =
    case r of
        Ok _ ->
            True

        Err _ ->
            False


{-| Builds `n` coordinate objects, without the document around them, and checks how many there are.
-}
coordBuild : Int -> Bool
coordBuild n =
    List.length (List.map JsonCoords.encodeCoordinate (List.range 0 (n - 1))) == n


{-| Builds the document and writes it as text. It checks only that the text has more than `n`
characters.
-}
coordEncode : Int -> Bool
coordEncode n =
    String.length (Encode.encode 0 (documentValue n)) > n


{-| Builds the document, writes it as text and parses the text to a `Value`. It checks only that
parsing succeeded.
-}
coordParse : Int -> Bool
coordParse n =
    isOk (Decode.decodeString Decode.value (Encode.encode 0 (documentValue n)))


{-| Builds the document, writes it as text and decodes the text to points. It checks the number of
points.
-}
coordDecode : Int -> Bool
coordDecode n =
    Result.map List.length (Decode.decodeString JsonCoords.decoder (Encode.encode 0 (documentValue n))) == Ok n


{-| Builds the document and decodes it to points without writing it as text. It checks the number of
points.
-}
coordDecodeValue : Int -> Bool
coordDecodeValue n =
    Result.map List.length (Decode.decodeValue JsonCoords.decoder (documentValue n)) == Ok n


{-| Parses `rowsJson` to a `Value` `size` times. It checks only that parsing succeeded.
-}
rowsParse : Int -> Bool
rowsParse size =
    List.all (\_ -> isOk (Decode.decodeString Decode.value rowsJson)) (List.range 1 size)


{-| Decodes `rowsJson` to records with `rowDecoder` `size` times, and checks the sum of the ids each
time.
-}
rowsDecode : Int -> Bool
rowsDecode size =
    List.all
        (\_ -> Result.map (List.foldl (\r acc -> acc + r.id) 0) (Decode.decodeString (Decode.list rowDecoder) rowsJson) == Ok (triangle rowCount))
        (List.range 1 size)


{-| The result of parsing `rowsJson` to a `Value`. `rowsDecodeValue` and `rowsField` share it, so
that their rounds do no parsing.
-}
parsedRows : Result Decode.Error Decode.Value
parsedRows =
    Decode.decodeString Decode.value rowsJson


{-| Decodes `parsedRows` to records with `rowDecoder` `size` times, and checks the sum of the ids
each time.
-}
rowsDecodeValue : Int -> Bool
rowsDecodeValue size =
    case parsedRows of
        Ok v ->
            List.all
                (\_ -> Result.map (List.foldl (\r acc -> acc + r.id) 0) (Decode.decodeValue (Decode.list rowDecoder) v) == Ok (triangle rowCount))
                (List.range 1 size)

        Err _ ->
            False


{-| Decodes only the `id` of each row of `parsedRows`, `size` times, and checks the sum of the ids
each time.
-}
rowsField : Int -> Bool
rowsField size =
    case parsedRows of
        Ok v ->
            List.all
                (\_ -> Result.map List.sum (Decode.decodeValue (Decode.list (Decode.field "id" Decode.int)) v) == Ok (triangle rowCount))
                (List.range 1 size)

        Err _ ->
            False
