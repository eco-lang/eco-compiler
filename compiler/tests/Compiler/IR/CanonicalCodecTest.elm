module Compiler.IR.CanonicalCodecTest exposing (suite)

{-| The field keys of a record literal are located names, so the codec of canonical expressions has
to write the region of a key as well as its name. If the encoder wrote bare names while the decoder
read located ones, an encoded type error that holds such an expression would not decode to the same
value.

The test encodes a `FieldUpdate` whose value is the record literal `{ x = 1, y = 2 }`, decodes it,
and expects an equal value. All its regions are `A.zero`. Among what is not tested: an `Update`
expression, whose keys are located names too.

-}

import Bytes.Decode
import Bytes.Encode
import Compiler.Core.Annotation as A
import Compiler.IR.Canonical as Can
import Data.Map
import Expect
import Test exposing (Test)


{-| Builds the literal `n`, with `n` as its expression id too.
-}
intE : Int -> Can.Expr
intE n =
    A.At A.zero { id = n, node = Can.Int n Nothing }


{-| The expression `{ x = 1, y = 2 }`.
-}
recordLiteral : Can.Expr
recordLiteral =
    A.At A.zero
        { id = 10
        , node =
            Can.Record
                (Data.Map.fromList A.toValue
                    [ ( A.At A.zero "x", intE 1 ), ( A.At A.zero "y", intE 2 ) ]
                )
        }


{-| Encodes a field update and decodes the bytes.
-}
roundTrip : Can.FieldUpdate -> Maybe Can.FieldUpdate
roundTrip fu =
    Bytes.Decode.decode Can.fieldUpdateDecoder
        (Bytes.Encode.encode (Can.fieldUpdateEncoder fu))


{-| The round trip of a field update that holds a record literal.
-}
suite : Test
suite =
    Test.describe "Regression: Canonical Record/Update field-key codec"
        [ Test.test "FieldUpdate holding a record literal round-trips" <|
            \_ ->
                let
                    fu =
                        Can.FieldUpdate A.zero recordLiteral
                in
                roundTrip fu |> Expect.equal (Just fu)
        ]
