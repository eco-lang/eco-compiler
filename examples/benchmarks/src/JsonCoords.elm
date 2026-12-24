module JsonCoords exposing (Coordinate, averages, bench, decoder, document, encodeCoordinate)

{-| Times JSON encoding and decoding of objects that hold floats, after the JSON benchmark of the
kostya/benchmarks collection.

The document holds a list of coordinate objects, each with the fields `x`, `y`, `z`, `name` and
`opts`, and a string, `info`. The workload, `bench`, encodes the document to text, decodes the
text and averages `x`, `y` and `z`.

-}

import Json.Decode as Decode exposing (Decoder)
import Json.Encode as Encode


{-| A point: the part of a coordinate object that is decoded.
-}
type alias Coordinate =
    { x : Float
    , y : Float
    , z : Float
    }


{-| Returns the point generated for index `i`. Its fields are computed from fractions over 1000003,
so that most of them take many digits to print.
-}
coordinate : Int -> Coordinate
coordinate i =
    let
        part k =
            toFloat (modBy 1000003 (i * k + 17)) / 1000003
    in
    Coordinate (part 7919 * 2 - 1) (part 104729 * 100) (part 1299709 / 3)


{-| Encodes the coordinate object for index `i`: the point generated for `i`, a `name` that
contains `i`, and an `opts` object that is the same for every index.
-}
encodeCoordinate : Int -> Encode.Value
encodeCoordinate i =
    let
        c =
            coordinate i
    in
    Encode.object
        [ ( "x", Encode.float c.x )
        , ( "y", Encode.float c.y )
        , ( "z", Encode.float c.z )
        , ( "name", Encode.string ("coord " ++ String.fromInt i) )
        , ( "opts", Encode.object [ ( "1", Encode.list identity [ Encode.int 1, Encode.bool True ] ) ] )
        ]


{-| Returns the JSON text of the document with the coordinate objects for `0 .. n-1`, without
indentation.
-}
document : Int -> String
document n =
    Encode.encode 0
        (Encode.object
            [ ( "coordinates", Encode.list encodeCoordinate (List.range 0 (n - 1)) )
            , ( "info", Encode.string "some info" )
            ]
        )


{-| A decoder for the points of a document, in order. It does not look at `name`, `opts` or `info`.
-}
decoder : Decoder (List Coordinate)
decoder =
    Decode.field "coordinates"
        (Decode.list
            (Decode.map3 Coordinate
                (Decode.field "x" Decode.float)
                (Decode.field "y" Decode.float)
                (Decode.field "z" Decode.float)
            )
        )


{-| Returns the averages of `x`, of `y` and of `z`, as a point. For an empty list all three are NaN.
-}
averages : List Coordinate -> Coordinate
averages coordinates =
    let
        count =
            toFloat (List.length coordinates)

        sum =
            List.foldl (\c s -> Coordinate (s.x + c.x) (s.y + c.y) (s.z + c.z)) (Coordinate 0 0 0) coordinates
    in
    Coordinate (sum.x / count) (sum.y / count) (sum.z / count)


{-| Encodes, decodes and averages a document of `n` coordinate objects, and returns whether the
checks passed.

The averages must equal exactly those of the generated points, added in the same order. Equal
averages do not show that every float came back unchanged. A small fixed document must also decode
to the point it spells out. With no coordinate objects the averages are NaN, which equals nothing,
so `n` must be at least 1.

-}
bench : Int -> Bool
bench n =
    let
        decoded =
            Decode.decodeString decoder (document n)

        kostya =
            Decode.decodeString decoder """{"coordinates":[{"x":2.0,"y":0.5,"z":0.25}]}"""
    in
    kostya
        == Ok [ Coordinate 2.0 0.5 0.25 ]
        && Result.map averages decoded
        == Ok (averages (List.map coordinate (List.range 0 (n - 1))))
