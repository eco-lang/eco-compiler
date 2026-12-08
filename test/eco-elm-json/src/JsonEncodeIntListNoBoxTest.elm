module JsonEncodeIntListNoBoxTest exposing (main)

{-| `Json.Encode.list` over Ints, Floats and Chars (plans/primitive-boxing-elimination.md
step 7, found by the corpus box census: 106,133 boxes in DecodeLargeArrayTest):
each `addEntry` call selects `Elm_Kernel_Json_addEntry_Int` (`_Float`, `_Char`),
which applies the encoder to the entry raw. Nothing is boxed.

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
