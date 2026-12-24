module TensorProps exposing (suite)

{-| Properties of `Tensor` that hold for generated shapes and element types, where the example tests
could miss a shape such as an empty tensor or a scalar.

  - Reshaping a tensor to one dimension and back gives the same tensor.
  - Transposing twice gives the same tensor.
  - `add` and `mul` of a matrix and a row give the same result in either argument order.
  - `fromBytes` of `toBytes`, with the element type and shape of the original, gives it back.
  - For two `I64` vectors, the sum of their `concat` is the sum of their sums.

`eco-test/tests/compat/compare.py` runs this suite as its `tensor` entry, on the native, JVM or
JavaScript target, and expects 6 passing tests.

-}

import Expect
import Fuzz exposing (Fuzzer)
import Tensor exposing (DType(..), Tensor)
import Test exposing (Test, describe, fuzz, fuzz2)


{-| A fuzzer for the six element types.
-}
dtypes : Fuzzer DType
dtypes =
    Fuzz.oneOfValues [ F64, F32, I64, I32, U8, Boolean ]


{-| A fuzzer for a tensor of rank 0 to 3 with each dimension 0 to 4. Its elements
count up from 0, which is exact in every element type but `Boolean`, where they become 0 or 1.
-}
tensor : Fuzzer Tensor
tensor =
    Fuzz.map2
        (\t dims ->
            Tensor.fromList t dims (List.map toFloat (List.range 0 (List.product dims - 1)))
                |> Maybe.withDefault (Tensor.fromFloatList [])
        )
        dtypes
        (Fuzz.listOfLengthBetween 0 3 (Fuzz.intRange 0 4))


{-| A fuzzer for a tensor of shape `[ m, n ]` and a row of shape `[ n ]` with the same element
type, which is not `Boolean` because `Boolean` tensors have no arithmetic.
-}
matrixAndRow : Fuzzer ( Tensor, Tensor )
matrixAndRow =
    Fuzz.map3
        (\t m n ->
            ( Tensor.fromList t [ m, n ] (List.map (\i -> toFloat (modBy 7 i)) (List.range 0 (m * n - 1)))
                |> Maybe.withDefault (Tensor.fromFloatList [])
            , Tensor.fromList t [ n ] (List.map (\i -> toFloat (3 - i)) (List.range 0 (n - 1)))
                |> Maybe.withDefault (Tensor.fromFloatList [])
            )
        )
        (Fuzz.oneOfValues [ F64, F32, I64, I32, U8 ])
        (Fuzz.intRange 1 4)
        (Fuzz.intRange 1 4)


{-| The six properties.
-}
suite : Test
suite =
    describe "Tensor"
        [ fuzz tensor "reshape to the flat shape and back" <|
            \t ->
                Tensor.reshape [ Tensor.size t ] t
                    |> Maybe.andThen (Tensor.reshape (Tensor.shape t))
                    |> Expect.equal (Just t)
        , fuzz tensor "transpose twice is the identity" <|
            \t -> Tensor.transpose (Tensor.transpose t) |> Expect.equal t
        , fuzz matrixAndRow "add broadcasts both ways alike" <|
            \( m, r ) -> Tensor.add m r |> Expect.equal (Tensor.add r m)
        , fuzz matrixAndRow "mul broadcasts both ways alike" <|
            \( m, r ) -> Tensor.mul m r |> Expect.equal (Tensor.mul r m)
        , fuzz tensor "fromBytes of toBytes" <|
            \t -> Tensor.fromBytes (Tensor.dtype t) (Tensor.shape t) (Tensor.toBytes t) |> Expect.equal (Just t)
        , fuzz2 (Fuzz.list (Fuzz.intRange -1000 1000)) (Fuzz.list (Fuzz.intRange -1000 1000)) "sum of concat is the sum of sums" <|
            \xs ys ->
                let
                    a =
                        Tensor.fromIntList I64 [ List.length xs ] xs |> Maybe.withDefault (Tensor.fromFloatList [])

                    b =
                        Tensor.fromIntList I64 [ List.length ys ] ys |> Maybe.withDefault (Tensor.fromFloatList [])
                in
                Tensor.concat 0 [ a, b ]
                    |> Maybe.map Tensor.sum
                    |> Expect.equal (Just (Tensor.sum a + Tensor.sum b))
        ]
