module KernelCallOverAppliedTest exposing (main)

{-| Kernel functions whose result is a function, applied to more arguments than the kernel takes.

`Debug.log label value` returns `value`. When `value` is a function, the call can be applied
further: `Debug.log "fn" String.reverse "abc"` is `String.reverse "abc"`. The same holds for
a fold whose accumulator is a function, and for `Debug.todo` at a function type.

A kernel takes the number of arguments its alias declares: `log : String -> a -> a` takes 2.
Counting the arrows of the type at the use instead gives more when `a` is a function, and the
kernel would then be called with every argument. That fails in several ways: the extra arguments
are ignored and the function itself is the result, the program aborts on a boxed `Int`, or the
compiler crashes on two signatures for one kernel.

The `Debug.todo` calls are compiled but never run, since each `pick` function is called with
`False`. The `BOXES` line also expects native code to box no `Int`, `Float` or `Char`.

-}

-- BOXES: 0
-- CHECK: fn: <function>
-- CHECK: direct: "cba"
-- CHECK: fn2: <function>
-- CHECK: twoMore: "xy"
-- CHECK: neg: <function>
-- CHECK: int: -3
-- CHECK: letFn: <function>
-- CHECK: viaLet: "cba"
-- CHECK: arg: "abc"
-- CHECK: nestedFn: <function>
-- CHECK: nested: "cba"
-- CHECK: foldl: "cba"
-- CHECK: todo: (2,3,4)
-- CHECK: get: Just 15
-- CHECK: arrayFoldl: 3
-- CHECK: seven: 7
-- CHECK: logInt: 7

import Array
import Html exposing (text)


{-| Returns `n + 1`. The branch not taken applies `Debug.todo` to one argument too many.
-}
pick : Bool -> Int -> Int
pick b n =
    if b then
        Debug.todo "never" n

    else
        n + 1


{-| Returns `n + 2`. The branch not taken applies `Debug.todo` to two arguments too many.
-}
pickOver : Bool -> Int -> Int
pickOver b n =
    if b then
        Debug.todo "never" n n

    else
        n + 2


{-| `Debug.todo` under a name of its own, at a type whose result is a function on `Int`.
-}
todoInt : String -> Int -> Int
todoInt =
    Debug.todo


{-| `Debug.todo` under a name of its own, at a type whose result is a function on `String`.
-}
todoString : String -> String -> String
todoString =
    Debug.todo


{-| Returns `n + 3`. The branch not taken gives `todoInt` and `todoString` each one
argument more than `Debug.todo` takes.
-}
pickValues : Bool -> Int -> Int
pickValues b n =
    if b then
        todoInt "never" n + String.length (todoString "never" "x")

    else
        n + 3


{-| Functions stored in an array, which `Array.get` and `Array.foldl` give back.
-}
functions : Array.Array (Int -> Int)
functions =
    Array.fromList [ negate, (+) 10 ]


{-| Returns `s` reversed. The function that `Debug.log` returns is bound by a `let` first.
-}
viaLet : String -> String
viaLet s =
    let
        f =
            Debug.log "letFn" String.reverse
    in
    f s


main =
    let
        _ =
            Debug.log "direct" (Debug.log "fn" String.reverse "abc")

        _ =
            Debug.log "twoMore" (Debug.log "fn2" (\a b -> a ++ b) "x" "y")

        _ =
            Debug.log "int" (Debug.log "neg" negate 3)

        _ =
            Debug.log "viaLet" (viaLet "abc")

        _ =
            Debug.log "nested" ((Debug.log "nestedFn") String.reverse (Debug.log "arg" "abc"))

        _ =
            Debug.log "foldl" (String.foldl (\_ acc -> acc) String.reverse "x" "abc")

        _ =
            Debug.log "todo" ( pick False 1, pickOver False 1, pickValues False 1 )

        _ =
            Debug.log "get" (Maybe.map (\g -> g 5) (Array.get 1 functions))

        _ =
            Debug.log "arrayFoldl" (Array.foldl (\g acc -> acc >> g) identity functions 7)

        _ =
            Debug.log "logInt" (Debug.log "seven" 7)
    in
    text ""
