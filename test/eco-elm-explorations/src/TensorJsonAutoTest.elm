module TensorJsonAutoTest exposing (main)

{-| The declaration of `Tensor` does not describe its values, so `Json.Auto` must not build or
read one by following it. The tests check that `Json.Auto.encode` writes an object naming the type
in place of a tensor inside a record, and that decoding JSON text at that record type fails.
-}

-- SKIP-JS: Json.Auto is native only (isSupported is False on JavaScript)
-- CHECK: encode: {"n":1,"t":{"$eco":"Json.Auto cannot encode Tensor.Tensor"}}
-- CHECK: decode: Err

import Json.Auto
import Json.Decode
import Json.Encode
import Tensor exposing (DType(..), Tensor)
import TensorTestHelp exposing (run)


{-| A record with one field that `Json.Auto` can convert and one that it cannot.
-}
type alias Holder =
    { n : Int, t : Tensor }


{-| The `Json.Auto` decoder at `Holder`, which fails on any JSON text.
-}
holderDecoder : Json.Decode.Decoder Holder
holderDecoder =
    Json.Auto.decoder


main =
    run
        [ "encode: " ++ Json.Encode.encode 0 (Json.Auto.encode { n = 1, t = Tensor.fromFloatList [ 1, 2 ] })
        , "decode: "
            ++ (case Json.Decode.decodeString holderDecoder "{\"n\":1,\"t\":[1,2]}" of
                    Ok _ ->
                        "Ok"

                    Err _ ->
                        "Err"
               )
        ]
