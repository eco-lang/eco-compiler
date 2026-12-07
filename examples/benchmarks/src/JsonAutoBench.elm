module JsonAutoBench exposing (decodeHandwritten, decodeText, encodeHandwritten, encodeText, roundTrip)

{-| eco/system's `Json.Auto` against handwritten JSON code, on dc-json-list-map5's 20,000 rows
(plans/json-value-native-representation.md, steps 5-6 exit): `roundTrip` encodes the rows with
`Json.Auto.encode` and decodes them back with `Json.Auto.decoder` (a view of its own type comes back at
once, so the cost doesn't grow with the rows); `encodeText` writes the rows' view as text, `encodeHandwritten`
the same rows with a handwritten encoder; `decodeText` decodes the rows' text with `Json.Auto.decoder`, which
jr-rows-decode does with a handwritten decoder; `decodeHandwritten` decodes the rows' view with that handwritten
decoder, which reads the view in place (step 7.3; jr-rows-decode-value does it on a parsed Value). Each workload
checks its own result. Native only.
-}

import DirectCallKernels exposing (rowCount, rowDecoder, rowsJson, triangle)
import Json.Auto
import Json.Decode as Decode
import Json.Encode as Encode


type alias Row =
    { id : Int, name : String, score : Float, active : Bool, tag : String }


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


idSum : List Row -> Int
idSum =
    List.foldl (\r acc -> acc + r.id) 0


decodeRows : Encode.Value -> Result Decode.Error (List Row)
decodeRows v =
    Decode.decodeValue Json.Auto.decoder v


decodeRowsText : String -> Result Decode.Error (List Row)
decodeRowsText s =
    Decode.decodeString Json.Auto.decoder s


{-| Checks the first row only: summing the 20,000 ids would cost more than the round trip it checks. The
whole list is checked once.
-}
roundTrip : Int -> Bool
roundTrip size =
    (Result.map idSum (decodeRows (Json.Auto.encode rows)) == Ok (triangle rowCount))
        && List.all (\_ -> Result.map List.head (decodeRows (Json.Auto.encode rows)) == Ok (List.head rows))
            (List.range 1 size)


encodeText : Int -> Bool
encodeText size =
    List.all (\_ -> String.length (Encode.encode 0 (Json.Auto.encode rows)) > rowCount * 40) (List.range 1 size)


encodeRow : Row -> Encode.Value
encodeRow r =
    Encode.object
        [ ( "active", Encode.bool r.active )
        , ( "id", Encode.int r.id )
        , ( "name", Encode.string r.name )
        , ( "score", Encode.float r.score )
        , ( "tag", Encode.string r.tag )
        ]


encodeHandwritten : Int -> Bool
encodeHandwritten size =
    List.all (\_ -> String.length (Encode.encode 0 (Encode.list encodeRow rows)) > rowCount * 40) (List.range 1 size)


decodeText : Int -> Bool
decodeText size =
    List.all (\_ -> Result.map idSum (decodeRowsText rowsJson) == Ok (triangle rowCount)) (List.range 1 size)


decodeHandwritten : Int -> Bool
decodeHandwritten size =
    let
        view =
            Json.Auto.encode rows
    in
    List.all
        (\_ -> Result.map (List.foldl (\r acc -> acc + r.id) 0) (Decode.decodeValue (Decode.list rowDecoder) view) == Ok (triangle rowCount))
        (List.range 1 size)
