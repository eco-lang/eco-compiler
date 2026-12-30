module ListMapNFunctionResultTest exposing (main)

{-| `List.map2`, `List.map3` and `Array.initialize` with a function whose result is itself a
function (`\a b -> \c -> a + b + c`), each result then applied.

The compiler merges `\a b -> \c -> ...` into one closure of three parameters, so a kernel's call
with two (or one) arguments is a partial application: its result is a function value, which is boxed
whatever kind the closure returns once saturated. A kernel that asked such a call for the closure's
saturated result kind (Int) would abort the program.

-}

-- CHECK: map2: [13,24]
-- CHECK: map3: [111,222]
-- CHECK: initialize: [10,11,12]

import Array
import Html exposing (text)


main =
    let
        adders =
            List.map2 (\a b -> \c -> a + b + c) [ 1, 2 ] [ 10, 20 ]

        adders3 =
            List.map3 (\a b c -> \d -> a + b + c + d) [ 1, 2 ] [ 10, 20 ] [ 100, 200 ]

        fromIndex =
            Array.initialize 3 (\i -> \x -> x + i)

        _ =
            Debug.log "map2" (List.map (\f -> f 2) adders)

        _ =
            Debug.log "map3" (List.map (\f -> f 0) adders3)

        _ =
            Debug.log "initialize" (List.map (\f -> f 10) (Array.toList fromIndex))
    in
    text "done"
