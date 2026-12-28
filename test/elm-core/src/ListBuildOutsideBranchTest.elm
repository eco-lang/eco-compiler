module ListBuildOutsideBranchTest exposing (main)

{-| Functions that build a list with `::`, where a part of the list is made in a `let` before the
`if` or `case` that uses it, or not.

Eco turns the `::` of a self-recursive function, and of a loop with an accumulator, into pushes on
a stack, and builds the list at the end. A push must run only when its element is in the result, and
in the order of the list. In `cut`, `b8`, `p`, `p2` and `stop` the `let` value is used by one branch
only, so a push for it would add elements that are not in the list, or put them in the wrong place.
`cut` is only called directly, as a use as a value can turn the pushes off.

The other functions have shapes near these: two elements for a call, a boxed, Float or Char element,
a non-empty end, a function also used as a value, and a `let` value that every branch uses.

The expected values are recorded from Elm on node.

-}

-- CHECK: b1: ([15,12,9,6,3],[[4,3,2,1],[8,6,4,2]])
-- CHECK: b2: ([1,16,0.75,9,0.5,4,0.25,1,0.5],[[0.5],[0.25,1,0.5]])
-- CHECK: b3: (['h','f','e','c','b','!'],[['y','!'],['}','{','z','!']])
-- CHECK: b4: (["30","20","12","6","2"],["4","3"])
-- CHECK: b5: [[2,3,5,6,8,9,11,12,14,15,17,18,20,-1],[1,5,9,3,12,3,2,4,7,7],[6,6],[-1]]
-- CHECK: b6: ([1,3,5,7,9,11,13,15,17,19],[[1,3,5,7,9,11,13,15,17,19],[]])
-- CHECK: b7: ([1,2,9,3,10,4,400,800,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20],[[1,2,9,3,10],[4,400,800,5]])
-- CHECK: b8: ([1,2,2],[[1,3,9,4],[3,9,6,9,5,5]])
-- CHECK: b8once: [3,9,1,3,9]
-- CHECK: b9: ([[3,2,1],[2,1],[1],[]],[[[1],[]]])
-- CHECK: flat: [1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,99]
-- CHECK: p: ([18,15,12,9,6,3],[[18,15,12,9,6,3,0]])
-- CHECK: p2: [20,5,19,18,18000,17,5,16,15,15000,14,5,13,12,12000,11,5,10,9,9000,8,5,7,6,6000,5,5,4,3,3000,2,5,1]
-- CHECK: big: (4501500,2500)
-- CHECK: cut: ([1,2,3,4,5],[[5],[1,2]])
-- CHECK: stop: ([70,6,5,4,3,2,1],[1,0],[2,1])

import Html exposing (text)

type Tree a = Leaf | Node (Tree a) a (Tree a)

b1 : Int -> Int -> List Int
b1 z n = if n <= 0 then [] else (n * z) :: b1 z (n - 1)

b2 : Int -> List Float
b2 n = if n <= 0 then [ 0.5 ] else toFloat n / 4 :: toFloat (n * n) :: b2 (n - 1)

b3 : Char -> Int -> List Char
b3 c n = if n <= 0 then [ '!' ] else if modBy 3 n == 0 then b3 c (n - 1) else Char.fromCode (Char.toCode c + n) :: b3 c (n - 1)

b4 : (Int -> Int -> List Int) -> Int -> List String
b4 h n = if n <= 0 then [] else String.fromInt (List.sum (h 2 n)) :: b4 h (n - 1)

b5 : List Int -> List Int
b5 xs =
    case xs of
        [] -> [ -1 ]
        [ a ] -> a :: a :: []
        a :: b :: rest ->
            if a > b then b :: a :: b5 rest
            else case modBy 3 a of
                0 -> a :: b5 (b :: rest)
                1 -> b :: b5 rest
                _ -> xs

b6 : List Int -> List Int
b6 xs =
    case xs of
        [] -> []
        a :: t ->
            let
                rest = b6 t
            in
            if modBy 2 a == 0 then rest else a :: rest

b7 : List Int -> List Int
b7 xs =
    case xs of
        [] -> []
        a :: t ->
            let
                m = (a * 100) :: (a * 200) :: t
            in
            a :: (case modBy 4 a of
                    0 -> m
                    1 -> b7 t
                    _ -> (a + 7) :: b7 t)

b8 : List Int -> List Int
b8 xs =
    case xs of
        [] -> []
        a :: t ->
            let
                rest = b8 t
                other = 9 :: rest
            in
            a :: (if modBy 3 a == 0 then other else if modBy 3 a == 1 then rest else [ a ])

b9 : Int -> List (List Int)
b9 n = if n <= 0 then [ [] ] else b1 1 n :: b9 (n - 1)

flat : Tree Int -> List Int -> List Int
flat t acc =
    case t of
        Leaf -> acc
        Node l x r -> flat l (x :: flat r acc)

cut : List Int -> List Int
cut xs =
    case xs of
        [] -> []
        h :: t ->
            let
                rest = cut t
            in
            h :: (if modBy 5 h /= 0 then rest else [])

{-| A loop that can end in the middle, with a value made before it is known whether it does. -}
stop : List Int -> List Int -> List Int
stop acc xs =
    case xs of
        [] -> acc
        h :: t ->
            let
                r = (h * 10) :: acc
            in
            if h > 6 then (if modBy 2 h == 1 then r else acc) else stop (h :: acc) t

p : List Int -> List Int -> List Int
p acc xs =
    case xs of
        [] -> acc
        h :: t ->
            let
                r = h :: acc
            in
            p (if modBy 3 h == 0 then r else acc) t

p2 : List Int -> List Int -> List Int
p2 acc xs =
    case xs of
        [] -> acc
        h :: t ->
            let
                r = (h * 1000) :: acc
            in
            p2 (h :: (case modBy 3 h of
                        0 -> r
                        1 -> acc
                        _ -> 5 :: acc)) t

mk : Int -> Int -> Tree Int
mk lo hi = if lo > hi then Leaf else let m = (lo + hi) // 2 in Node (mk lo (m - 1)) m (mk (m + 1) hi)

main =
    let
        l = List.range 1 20
        _ = Debug.log "b1" (b1 3 5, List.map (\f -> f 4) [ b1 1, b1 2 ])
        _ = Debug.log "b2" (b2 4, List.map b2 [ 0, 1 ])
        _ = Debug.log "b3" (b3 'a' 7, List.map2 b3 [ 'x', 'y' ] [ 1, 4 ])
        _ = Debug.log "b4" (b4 b1 5, b4 (\u v -> [ u, v ]) 2)
        _ = Debug.log "b5" (List.map b5 [ l, [ 5, 1, 9, 12, 3, 3, 4, 2, 7 ], [ 6 ], [] ])
        _ = Debug.log "b6" (b6 l, List.map b6 [ l, [ 2 ] ])
        _ = Debug.log "b7" (b7 l, List.map b7 [ [ 1, 2, 3 ], [ 4, 5 ] ])
        _ = Debug.log "b8" (b8 l, List.map b8 [ [ 1, 3, 4 ], [ 3, 6, 5, 1 ] ])
        _ = Debug.log "b8once" (b8 [ 3, 1, 3 ])
        _ = Debug.log "b9" (b9 3, List.map b9 [ 1 ])
        _ = Debug.log "flat" (flat (mk 1 15) [ 99 ])
        _ = Debug.log "p" (p [] l, List.map (p [ 0 ]) [ l ])
        _ = Debug.log "p2" (p2 [] l)
        _ = Debug.log "big" (List.sum (b1 1 3000), List.length (b6 (List.range 1 5000)))
        _ = Debug.log "cut" (cut (List.range 1 12), [ cut [ 5, 1 ], cut [ 1, 2 ] ])
        _ = Debug.log "stop" (stop [] l, stop [ 0 ] [ 1, 8, 2 ], stop [] [ 1, 2 ])
    in
    text "done"
