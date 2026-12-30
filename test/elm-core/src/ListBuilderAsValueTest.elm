module ListBuilderAsValueTest exposing (main)

{-| Functions that put an element in front of the list a call of themselves gives. The back end
makes two functions of each: one that pushes the elements on a stack and calls itself, and one of
the old name that calls it and builds the list from the stack (plans/spooky-relation-cures.md
step 16). Each is called here and used as a value too, which must give the same list.

  - Elements of each kind: Int, Float, Char, and a String.
  - A builder whose elements are lists that it builds with another builder, so that the two use the
    stack at once, and one that calls itself through a value.
  - A recursion of 100,000 calls.

-}

-- CHECK: ints: ([15,10,5],[15,10,5])
-- CHECK: floats: ([1.5,1],[1.5,1])
-- CHECK: chars: (['c','b'],['c','b'])
-- CHECK: strings: (["b!","a!"],["b!","a!"])
-- CHECK: nested: ([[3,2,1],[2,1],[1]],[[3,2,1],[2,1],[1]])
-- CHECK: through a value: [3,2,1]
-- CHECK: after: [2,1,9]
-- CHECK: deep: (100000,5000050000,True)

import Html


ints : Int -> Int -> List Int
ints k n =
    if n <= 0 then
        []

    else
        (n * k) :: ints k (n - 1)


floats : List Float -> List Float
floats xs =
    case xs of
        [] ->
            []

        x :: rest ->
            (x / 2) :: floats rest


chars : Int -> List Char
chars n =
    if n <= 0 then
        []

    else
        Char.fromCode (97 + n) :: chars (n - 1)


strings : List String -> List String
strings xs =
    case xs of
        [] ->
            []

        x :: rest ->
            (x ++ "!") :: strings rest


nested : Int -> List (List Int)
nested n =
    if n <= 0 then
        []

    else
        ints 1 n :: nested (n - 1)


call : (a -> b) -> a -> b
call f x =
    f x


throughValue : Int -> List Int
throughValue n =
    if n <= 0 then
        []

    else
        n :: call throughValue (n - 1)


before : List Int -> Int -> List Int
before rest n =
    if n <= 0 then
        rest

    else
        n :: before rest (n - 1)


twice : (a -> b) -> a -> ( b, b )
twice f x =
    ( f x, call f x )


main : Html.Html msg
main =
    let
        _ =
            Debug.log "ints" ( ints 5 3, List.concatMap (ints 5) [ 3 ] )

        _ =
            Debug.log "floats" ( floats [ 3, 2 ], List.concatMap floats [ [ 3, 2 ] ] )

        _ =
            Debug.log "chars" ( chars 2, List.concatMap chars [ 2 ] )

        _ =
            Debug.log "strings" (twice strings [ "b", "a" ])

        _ =
            Debug.log "nested" (twice nested 3)

        _ =
            Debug.log "through a value" (throughValue 3)

        _ =
            Debug.log "after" (call (before [ 9 ]) 2)

        deep =
            ints 1 100000

        _ =
            Debug.log "deep" ( List.length deep, List.sum deep, call (ints 1) 100000 == deep )
    in
    Html.text "ok"
