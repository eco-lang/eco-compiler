module JsonPhases exposing (coordBuild, coordDecode, coordDecodeValue, coordEncode, coordParse, rowsDecode, rowsDecodeValue, rowsField, rowsParse)

{-| The phases of the `json` and `dc-json-list-map5` workloads, one workload each, so that the
difference between two of them is the cost of one phase (plans/json-value-native-representation.md
step 0.5): `jp-*` build, encode, parse and decode the coordinates document; `jr-*` parse and decode
dc-json-list-map5's rows. Each workload checks its own result.
-}

import DirectCallKernels exposing (rowCount, rowDecoder, rowsJson, triangle)
import Json.Decode as Decode
import Json.Encode as Encode
import JsonCoords


documentValue : Int -> Encode.Value
documentValue n =
    Encode.object
        [ ( "coordinates", Encode.list JsonCoords.encodeCoordinate (List.range 0 (n - 1)) )
        , ( "info", Encode.string "some info" )
        ]


isOk : Result e a -> Bool
isOk r =
    case r of
        Ok _ ->
            True

        Err _ ->
            False


coordBuild : Int -> Bool
coordBuild n =
    List.length (List.map JsonCoords.encodeCoordinate (List.range 0 (n - 1))) == n


coordEncode : Int -> Bool
coordEncode n =
    String.length (Encode.encode 0 (documentValue n)) > n


coordParse : Int -> Bool
coordParse n =
    isOk (Decode.decodeString Decode.value (Encode.encode 0 (documentValue n)))


coordDecode : Int -> Bool
coordDecode n =
    Result.map List.length (Decode.decodeString JsonCoords.decoder (Encode.encode 0 (documentValue n))) == Ok n


coordDecodeValue : Int -> Bool
coordDecodeValue n =
    Result.map List.length (Decode.decodeValue JsonCoords.decoder (documentValue n)) == Ok n


rowsParse : Int -> Bool
rowsParse size =
    List.all (\_ -> isOk (Decode.decodeString Decode.value rowsJson)) (List.range 1 size)


rowsDecode : Int -> Bool
rowsDecode size =
    List.all
        (\_ -> Result.map (List.foldl (\r acc -> acc + r.id) 0) (Decode.decodeString (Decode.list rowDecoder) rowsJson) == Ok (triangle rowCount))
        (List.range 1 size)


parsedRows : Result Decode.Error Decode.Value
parsedRows =
    Decode.decodeString Decode.value rowsJson


rowsDecodeValue : Int -> Bool
rowsDecodeValue size =
    case parsedRows of
        Ok v ->
            List.all
                (\_ -> Result.map (List.foldl (\r acc -> acc + r.id) 0) (Decode.decodeValue (Decode.list rowDecoder) v) == Ok (triangle rowCount))
                (List.range 1 size)

        Err _ ->
            False


rowsField : Int -> Bool
rowsField size =
    case parsedRows of
        Ok v ->
            List.all
                (\_ -> Result.map List.sum (Decode.decodeValue (Decode.list (Decode.field "id" Decode.int)) v) == Ok (triangle rowCount))
                (List.range 1 size)

        Err _ ->
            False
