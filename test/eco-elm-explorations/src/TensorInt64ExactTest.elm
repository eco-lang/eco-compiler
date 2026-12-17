module TensorInt64ExactTest exposing (main)

{-| I64 elements above 2^53 enter through `fromIntList` and leave through `toIntList` exactly, and the I64
clamp reads back as 2^63 - 1 (plans/eco-0.3.0-elm-explorations-04-tensor-experimental-api.md, Design 3).
On JavaScript an Elm Int is a double, so neither the literal 2^53 + 1 nor the clamped value can reach Elm
exactly there; the JS kernel stores the BigInt it is given.
-}

-- SKIP-JS: Elm's Int is a double on JavaScript, so Ints above 2^53 are not exact there
-- CHECK: fromIntList/toIntList: Just [9007199254740993,-9007199254740993,9223372036854775807,-9223372036854775808]
-- CHECK: clamped: Just [9223372036854775807,-9223372036854775808,0]
-- CHECK: wrap: Just [-9223372036854775808]
-- CHECK: cast to I64 and back: Just [9007199254740993]

import Tensor exposing (DType(..))
import TensorTestHelp exposing (run)


{-| An Int read at run time, so that no compiler stage (Stage 1 runs on JavaScript) folds it through a
double.
-}
int : String -> Int
int s =
    Maybe.withDefault 0 (String.toInt s)


main =
    run
        [ "fromIntList/toIntList: "
            ++ Debug.toString
                (Maybe.map Tensor.toIntList
                    (Tensor.fromIntList I64 [ 4 ] (List.map int [ "9007199254740993", "-9007199254740993", "9223372036854775807", "-9223372036854775808" ]))
                )
        , "clamped: " ++ Debug.toString (Maybe.map Tensor.toIntList (Tensor.fromList I64 [ 3 ] [ 1.0e19, -1.0e19, 0 / 0 ]))
        , "wrap: "
            ++ Debug.toString
                (Maybe.map2 (\a b -> Tensor.toIntList (Tensor.add a b))
                    (Tensor.fromIntList I64 [ 1 ] [ int "9223372036854775807" ])
                    (Tensor.fromIntList I64 [ 1 ] [ 1 ])
                )
        , "cast to I64 and back: "
            ++ Debug.toString (Maybe.map (Tensor.cast I64 >> Tensor.toIntList) (Tensor.fromIntList I64 [ 1 ] [ int "9007199254740993" ]))
        ]
