module TemplateCallbackFunctionValueTest exposing (main)

{-| Code generation can replace a call of an array, `String` or `List` function by a _template_, a
loop that calls the callback's code directly. That is right only when the code is known and takes
all of the callback's arguments at once.

The callbacks here are top-level functions defined by an `if` on two functions. The compiler moves
such a definition into a top-level value that is computed once and holds the chosen closure. What
is left under the name `step` takes one argument and applies that closure, while a fold passes two.
`Compiler.MonoOpt.AbiCloning` must not name it as a template's callee: with `step` named for
`Array.foldl`, the call would have the wrong number of arguments and lowering would crash.

`step x acc` is `x - acc`, so over [1,2,3] from 0 `foldl` goes through 1, 1, 2 and `foldr` through
3, -1, 2.

-}

-- CHECK: array foldl: 2
-- CHECK: array foldr: 2
-- CHECK: array map: [2,4,6]
-- CHECK: string map: "bcd"
-- CHECK: list foldl: 2
-- CHECK: list map: [2,4,6]

import Array
import Html exposing (text)


{-| Returns the sum of 1 to `n`. A recursive call in the condition of each callback's `if`, meant to
keep the choice of lambda from being made at compile time.
-}
sumTo : Int -> Int
sumTo n =
    if n <= 0 then
        0

    else
        n + sumTo (n - 1)


{-| Subtracts the accumulator from the element: the condition is false, as `sumTo 3` is 6.
-}
step : Int -> Int -> Int
step =
    if sumTo 3 > 20 then
        \a b -> a * b

    else
        \a b -> a - b


{-| Doubles its argument, by the second lambda of its `if`.
-}
double : Int -> Int
double =
    if sumTo 3 > 20 then
        \a -> a + 1

    else
        \a -> a * 2


{-| Returns the character one code point on, by the second branch of its `if`.
-}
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
