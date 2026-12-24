module TensorBytesTest exposing (main)

{-| Bytes made by `Tensor.toBytes` may be read by another program, so a wrong byte order or
element width would corrupt data without an error. These tests check:

  - the octets `toBytes` writes for each element type, and for an empty tensor: little-endian,
    with no header;
  - tensors that go through `toBytes` and back through `Tensor.fromBytes`;
  - `fromBytes` on bytes made with `Bytes.Encode`, where a `Boolean` byte other than 0 is read as
    1;
  - `Nothing` for too few bytes, too many bytes and a negative dimension;
  - that `Bytes.Decode` reads the output of `toBytes`.

-}

-- CHECK: F64: [0,0,0,0,0,0,240,63,0,0,0,0,0,0,4,192]
-- CHECK: F32: [0,0,128,63]
-- CHECK: I64: [1,0,0,0,0,0,0,0,255,255,255,255,255,255,255,255]
-- CHECK: I32: [2,1,0,0,254,255,255,255]
-- CHECK: U8: [0,1,254,255]
-- CHECK: Boolean: [1,0,1]
-- CHECK: empty: []
-- CHECK: round trip F64: Just F64 [2] [1,-2.5]
-- CHECK: round trip I32 [2,2]: Just I32 [2,2] [1,2,3,-4]
-- CHECK: F32 from encoder: Just F32 [2] [1.5,-0.25]
-- CHECK: I64 from encoder: Just I64 [1] [7]
-- CHECK: Boolean normalised: Just Boolean [3] [0,1,1]
-- CHECK: width short: Nothing
-- CHECK: width long: Nothing
-- CHECK: bad shape: Nothing
-- CHECK: empty from empty: Just I32 [3,0] []
-- CHECK: decode F64 back: Just (0.1,3)
-- EXIT: 0

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Decode as D
import Bytes.Encode as E
import Tensor exposing (DType(..), Tensor)
import TensorTestHelp exposing (ints, maybeT, run)


{-| Returns the tensor `Tensor.fromList` makes, or an empty `F64` tensor when it refuses the
arguments.
-}
t : DType -> List Int -> List Float -> Tensor
t d s xs =
    Maybe.withDefault (Tensor.fromFloatList []) (Tensor.fromList d s xs)


{-| Returns the bytes as a list of unsigned 8-bit integers, printed by `ints`.
-}
octets : Bytes -> String
octets b =
    let
        step ( n, acc ) =
            if n <= 0 then
                D.succeed (D.Done (List.reverse acc))

            else
                D.map (\x -> D.Loop ( n - 1, x :: acc )) D.unsignedInt8
    in
    ints (Maybe.withDefault [] (D.decode (D.loop ( Bytes.width b, [] ) step) b))


main =
    run
        [ "F64: " ++ octets (Tensor.toBytes (t F64 [ 2 ] [ 1, -2.5 ]))
        , "F32: " ++ octets (Tensor.toBytes (t F32 [ 1 ] [ 1 ]))
        , "I64: " ++ octets (Tensor.toBytes (t I64 [ 2 ] [ 1, -1 ]))
        , "I32: " ++ octets (Tensor.toBytes (t I32 [ 2 ] [ 258, -2 ]))
        , "U8: " ++ octets (Tensor.toBytes (t U8 [ 2, 2 ] [ 0, 1, 254, 255 ]))
        , "Boolean: " ++ octets (Tensor.toBytes (t Boolean [ 3 ] [ 1, 0, 5 ]))
        , "empty: " ++ octets (Tensor.toBytes (t F64 [ 0 ] []))
        , "round trip F64: " ++ maybeT (Tensor.fromBytes F64 [ 2 ] (Tensor.toBytes (t F64 [ 2 ] [ 1, -2.5 ])))
        , "round trip I32 [2,2]: " ++ maybeT (Tensor.fromBytes I32 [ 2, 2 ] (Tensor.toBytes (t I32 [ 4 ] [ 1, 2, 3, -4 ])))
        , "F32 from encoder: " ++ maybeT (Tensor.fromBytes F32 [ 2 ] (E.encode (E.sequence [ E.float32 LE 1.5, E.float32 LE -0.25 ])))
        , "I64 from encoder: " ++ maybeT (Tensor.fromBytes I64 [ 1 ] (E.encode (E.sequence [ E.unsignedInt32 LE 7, E.unsignedInt32 LE 0 ])))
        , "Boolean normalised: " ++ maybeT (Tensor.fromBytes Boolean [ 3 ] (E.encode (E.sequence (List.map E.unsignedInt8 [ 0, 2, 255 ]))))
        , "width short: " ++ maybeT (Tensor.fromBytes F64 [ 2 ] (E.encode (E.float64 LE 1)))
        , "width long: " ++ maybeT (Tensor.fromBytes U8 [ 1 ] (E.encode (E.unsignedInt16 LE 1)))
        , "bad shape: " ++ maybeT (Tensor.fromBytes U8 [ -1 ] (E.encode (E.sequence [])))
        , "empty from empty: " ++ maybeT (Tensor.fromBytes I32 [ 3, 0 ] (E.encode (E.sequence [])))
        , "decode F64 back: " ++ Debug.toString (D.decode (D.map2 Tuple.pair (D.float64 LE) (D.float64 LE)) (Tensor.toBytes (t F64 [ 2 ] [ 0.1, 3 ])))
        ]
