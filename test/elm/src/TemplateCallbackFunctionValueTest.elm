module TemplateCallbackFunctionValueTest exposing (main)

{-| A top-level function defined by an `if` on two lambdas, passed as the callback of a JsArray,
String or List template (plans/eco-span-03, 04, 05). Global optimization moves such a definition into a
CAF, and its specialization takes one argument and applies the CAF's closure, so it is not a callee the
template may call directly with all of the callback's arguments: AbiCloning must not stamp it.
`Array.foldl` used to name it as its callee, and lowering then crashed on the call's argument count.

`step x acc = x - acc`: foldl over [1,2,3] from 0 is 1, 1, 2; foldr is 3, -1, 2. `double` doubles,
`next` moves a Char on by one code point.

-}

-- CHECK: array foldl: 2
-- CHECK: array foldr: 2
-- CHECK: array map: [2,4,6]
-- CHECK: string map: "bcd"
-- CHECK: list foldl: 2
-- CHECK: list map: [2,4,6]

import Array
import Html exposing (text)


sumTo : Int -> Int
sumTo n =
    if n <= 0 then
        0

    else
        n + sumTo (n - 1)


step : Int -> Int -> Int
step =
    if sumTo 3 > 20 then
        \a b -> a * b

    else
        \a b -> a - b


double : Int -> Int
double =
    if sumTo 3 > 20 then
        \a -> a + 1

    else
        \a -> a * 2


next : Char -> Char
next =
    if sumTo 3 > 20 then
        identity

    else
        \c -> Char.fromCode (Char.toCode c + 1)


main =
    let
        arr =
            Array.fromList [ 1, 2, 3 ]

        _ =
            Debug.log "array foldl" (Array.foldl step 0 arr)

        _ =
            Debug.log "array foldr" (Array.foldr step 0 arr)

        _ =
            Debug.log "array map" (Array.toList (Array.map double arr))

        _ =
            Debug.log "string map" (String.map next "abc")

        _ =
            Debug.log "list foldl" (List.foldl step 0 [ 1, 2, 3 ])

        _ =
            Debug.log "list map" (List.map double [ 1, 2, 3 ])
    in
    text "done"
