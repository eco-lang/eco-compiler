module JsArrayInitializeFromListFloatUnboxedTest exposing (main)

{-| An `Array` of Floats holds them natively as raw values, not as pointers to boxed ones. The
runtime must know which kind an array holds, or it would read an element's bits as something else.

The program makes an `Array` from the list `[1.5, 2.5]` with `Array.fromList` and turns it back
into a list with `Array.foldr (::) []`. It logs the result and whether it equals the original.
Natively the array is filled by `initializeFromList` in elm-kernel/src/core/JsArray.cpp.

-}

-- CHECK: result: [1.5,2.5]
-- CHECK: match: True

import Array
import Html exposing (text)


main =
    let
        original = [1.5, 2.5]
        arr = Array.fromList original
        reconstructed = Array.foldr (::) [] arr
        _ = Debug.log "result" reconstructed
        _ = Debug.log "match" (reconstructed == original)
    in
    text "done"
