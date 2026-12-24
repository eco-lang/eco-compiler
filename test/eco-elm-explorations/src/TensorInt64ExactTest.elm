module TensorInt64ExactTest exposing (main)

{-| An `I64` element above 2^53 can be rounded if it passes through a `Float` on its way in or out,
and the result still looks plausible. These tests check that such integers go through
`fromIntList` and `toIntList` unchanged, up to both ends of the 64-bit range, and through a `cast`
of an `I64` tensor to its own type. They also check that `fromList` clamps a `Float` out of range
to the nearest end and turns NaN into 0, and that `add` wraps around.
-}

-- SKIP-JS: Elm's Int is a double on JavaScript, so Ints above 2^53 are not exact there
-- CHECK: fromIntList/toIntList: Just [9007199254740993,-9007199254740993,9223372036854775807,-9223372036854775808]
-- CHECK: clamped: Just [9223372036854775807,-9223372036854775808,0]
-- CHECK: wrap: Just [-9223372036854775808]
-- CHECK: cast to I64 and back: Just [9007199254740993]

import Tensor exposing (DType(..))
import TensorTestHelp exposing (run)


{-| Returns the integer written in `s`, or 0 if there is none.

The large numbers are strings read at run time because the compiler itself may run on JavaScript,
where a literal above 2^53 could be rounded.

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
