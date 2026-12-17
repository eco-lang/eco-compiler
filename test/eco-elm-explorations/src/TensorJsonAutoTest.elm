module TensorJsonAutoTest exposing (main)

{-| `Json.Auto` and a `Tensor` (plans/eco-0.3.0-elm-explorations-04-tensor-experimental-api.md): a tensor is
an opaque type (`Visibility.opaqueTypes`), so `Json.Auto.encode` writes the sentinel object in its place
and `decoder` at a type holding one always fails.
-}

-- SKIP-JS: Json.Auto is native only (isSupported is False on JavaScript)
-- CHECK: encode: {"n":1,"t":{"$eco":"Json.Auto cannot encode Tensor.Tensor"}}
-- CHECK: decode: Err

import Json.Auto
import Json.Decode
import Json.Encode
import Tensor exposing (DType(..), Tensor)
import TensorTestHelp exposing (run)


type alias Holder =
    { n : Int, t : Tensor }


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
