module JsonEncodeIntListNoBoxTest exposing (main)

{-| `Json.Encode.list` over `Int`s, `Float`s and `Char`s encodes the right values and allocates no
boxed primitive.

`Json.Encode.list` hands each entry to the kernel function `addEntry`, which has a variant for each
of the three types that takes the entry as a raw number and applies the encoder to it. The `BOXES`
line would fail if entries were boxed on the way, and the MLIR check requires the `Int` variant. The
last line encodes 10,000 `Int`s, decodes them again and checks their sum.

-}

-- BOXES: 0
-- CHECK: ints: "[1,2,3,4,5]"
-- CHECK: floats: "[1.5,2.5]"
-- CHECK: chars: "[\"a\",\"b\"]"
-- CHECK: big: 50005000
-- CHECK-MLIR: @Elm_Kernel_Json_addEntry_Int

import Html
import Json.Decode as D
import Json.Encode as E


main =
    let
        _ =
            Debug.log "ints" (E.encode 0 (E.list E.int (List.range 1 5)))

        _ =
            Debug.log "floats" (E.encode 0 (E.list E.float [ 1.5, 2.5 ]))

        _ =
            Debug.log "chars" (E.encode 0 (E.list (\c -> E.string (String.fromChar c)) [ 'a', 'b' ]))

        big =
            E.list E.int (List.range 1 10000)
                |> D.decodeValue (D.list D.int)
                |> Result.map List.sum
                |> Result.withDefault 0

        _ =
            Debug.log "big" big
    in
    Html.text "done"
