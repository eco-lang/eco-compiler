module BytesFrame exposing (bench, benchPrefixed)

{-| Times encoding a list of fixed-width records to `Bytes`, with and without the list's length before
it.

The list is a _scene_ of 2,000 triangles, and a _frame_ is one encoding of the whole scene. A triangle
takes 16 bytes: an unsigned 32-bit id and three `float32` coordinates. Each workload encodes the same
scene `n` times:

  - `bench` (bytes-frame) writes the triangles alone, as a `sequence` of a `List.map`.
  - `benchPrefixed` (bytes-frame-prefixed) writes the number of triangles first, as an unsigned
    32-bit number.

The check is that every frame has the right width and that the last one decodes back to the scene.
The contents of the earlier frames are not looked at. With `n` below 1 there is no frame to check, and
the result is `True`. The coordinates are multiples of 1/4 below 1,024, which `float32` holds exactly,
so the decoded scene can be compared with `==`.

-}

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Decode as Decode exposing (Decoder, Step(..))
import Bytes.Encode as Encode


{-| One record of the scene: an `id` that fits in 32 bits, and the coordinates of one point.
-}
type Triangle
    = Triangle { id : Int, x : Float, y : Float, z : Float }


{-| The number of triangles in the scene.
-}
triangleCount : Int
triangleCount =
    2000


{-| The triangles that every frame encodes. Their coordinates are multiples of 1/4 from 0 to 1,023.75,
so encoding them as `float32` loses nothing.
-}
scene : List Triangle
scene =
    List.map
        (\i ->
            Triangle
                { id = i * 2654435761 |> modBy 4294967296
                , x = toFloat (modBy 4096 (i * 37)) / 4
                , y = toFloat (modBy 4096 (i * 101 + 5)) / 4
                , z = toFloat (modBy 4096 (i * 7 + 11)) / 4
                }
        )
        (List.range 0 (triangleCount - 1))


{-| Produces an encoder for a triangle's 16 bytes: the id, then `x`, `y` and `z`, all little-endian.
-}
encodeTriangle : Triangle -> Encode.Encoder
encodeTriangle (Triangle t) =
    Encode.sequence
        [ Encode.unsignedInt32 LE t.id
        , Encode.float32 LE t.x
        , Encode.float32 LE t.y
        , Encode.float32 LE t.z
        ]


{-| Encodes the triangles one after another, with nothing before them.
-}
encodeFrame : List Triangle -> Bytes
encodeFrame triangles =
    Encode.encode (Encode.sequence (List.map encodeTriangle triangles))


{-| Encodes the number of triangles in 4 bytes, little-endian, and then the triangles.
-}
encodeFramePrefixed : List Triangle -> Bytes
encodeFramePrefixed triangles =
    Encode.encode
        (Encode.sequence
            (Encode.unsignedInt32 LE (List.length triangles) :: List.map encodeTriangle triangles)
        )


{-| A decoder for one triangle as `encodeTriangle` writes it.
-}
decodeTriangle : Decoder Triangle
decodeTriangle =
    Decode.map4 (\id x y z -> Triangle { id = id, x = x, y = y, z = z })
        (Decode.unsignedInt32 LE)
        (Decode.float32 LE)
        (Decode.float32 LE)
        (Decode.float32 LE)


{-| Produces a decoder for `count` triangles, one after another.
-}
decodeTriangles : Int -> Decoder (List Triangle)
decodeTriangles count =
    Decode.loop ( count, [] )
        (\( left, acc ) ->
            if left <= 0 then
                Decode.succeed (Done (List.reverse acc))

            else
                Decode.map (\t -> Loop ( left - 1, t :: acc )) decodeTriangle
        )


{-| Encodes the scene `n` times with `encode`, and returns whether every frame is `width` bytes and the
last one decodes back to the scene with `decoder`. With `n` below 1 nothing is encoded, and the result
is `True`.
-}
run : (List Triangle -> Bytes) -> Int -> Decoder (List Triangle) -> Int -> Bool
run encode width decoder n =
    let
        triangles =
            scene

        go : Int -> Bool -> Maybe Bytes -> ( Bool, Maybe Bytes )
        go left ok last =
            if left <= 0 then
                ( ok, last )

            else
                let
                    bytes =
                        encode triangles
                in
                go (left - 1) (ok && Bytes.width bytes == width) (Just bytes)
    in
    case go n True Nothing of
        ( True, Just bytes ) ->
            Decode.decode decoder bytes == Just triangles

        ( ok, Nothing ) ->
            ok

        ( False, _ ) ->
            False


{-| Encodes the scene `n` times without a length, and returns whether every frame had the right width
and the last one decoded back to the scene. With `n` below 1 it returns `True`.
-}
bench : Int -> Bool
bench n =
    run encodeFrame (16 * triangleCount) (decodeTriangles triangleCount) n


{-| Encodes the scene `n` times with its length first, and returns whether every frame had the right
width and the last one decoded back to the scene. The decoder reads as many triangles as the length
says. With `n` below 1 it returns `True`.
-}
benchPrefixed : Int -> Bool
benchPrefixed n =
    run encodeFramePrefixed
        (4 + 16 * triangleCount)
        (Decode.unsignedInt32 LE |> Decode.andThen decodeTriangles)
        n
