module HashedViewTest exposing (main)

{-| `Hash.hashed (Ctor ...)` of a constructor built in place (plans/hashed-self-hashing-constructors.md
Phase 2): natively the object gets a hash slot, filled by an inline chain that reproduces the walker, and
its `Hashed` is a view of it (HEAP_090, HEAP_091, CGEN_097); a value built elsewhere, a bare or nullary
constructor, or a primitive is wrapped by the kernel as before. Checks, over a tagged union with Int,
Float, Char, String and `Hashed` fields, a `List (Hashed _)`, a `List String`, a list of tuples and a list
of records of 0, 1, 2, 200 and 300 elements (past the walker's 256-item budget), a 30-field constructor (an extension kind word before the
slot) and nested children:

  - the stored hash is the walker's (`TestHash.hash h == TestHash.hash (value h)`), also after collections;
  - `==` of views, wrappers and both mixed, and `value` back to the plain value;
  - `Hash.hashed (value v)` views the same object again, and a `Hashed` of a `Hashed` wraps;
  - `Debug.toString` prints a view as its value;
  - a `HashedSet` interns views and wrappers of equal values as one;
  - a String of 32 units or more is its own `Hashed` (Phase 4), a shorter one is wrapped.

The Bools are the same on both backends.

-}

-- CHECK: identity: [True,True,True,True,True,True,True,True,True,True,True,True]
-- CHECK: lists: [True,True,True,True,True,True,True,True,True,True,True,True]
-- CHECK: equality: [True,True,True,True,True,True]
-- CHECK: values: [True,True,True]
-- CHECK: reviewed: [True,True]
-- CHECK: toString: [True,True,True]
-- CHECK: strings: [True,True,True,True,True,True,True,True]
-- CHECK: show: Pair (Leaf 1) (Named "x" [Leaf 2])
-- CHECK: interned: 3
-- CHECK: afterGc: [True,True,True]
-- CHECK-MODE: optimized
-- CHECK-MLIR: eco.hashed.view
-- CHECK-MLIR: hash_slot

import Hash exposing (Hashed, hashed, value)
import HashedSet
import System
import Task
import TestHash


type Node
    = Leaf Int
    | Pair (Hashed Node) (Hashed Node)
    | Named String (List (Hashed Node))
    | Mixed Float Char Bool String
    | Tags (List String) Int
    | Fields (List ( String, Hashed Node )) (Maybe String)
    | Recs (List { k : String, v : Int, w : ( Char, Float ) })
    | Wide Int Int Int Int Int Int Int Int Int Int Int Int Int Int Int Int Int Int Int Int Int Int Int Int Int Int Int Int Int String


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| The stored hash of `h` is the walker's hash of its value.
-}
consistent : Hashed Node -> Bool
consistent h =
    TestHash.hash h == TestHash.hash (value h)


leaf : Int -> Hashed Node
leaf n =
    hashed (Leaf n)


{-| Built where the call cannot see the constructor: the kernel wraps it.
-}
wrapped : Node -> Hashed Node
wrapped n =
    hashed n


named : String -> Int -> Hashed Node
named s k =
    hashed (Named s (List.map leaf (List.range 1 k)))


tags : Int -> Hashed Node
tags k =
    hashed (Tags (List.map String.fromInt (List.range 1 k)) k)


wide : Int -> Hashed Node
wide i =
    hashed (Wide i 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26 27 28 29 "wide")


report : () -> ()
report () =
    let
        a =
            leaf 1

        b =
            hashed (Pair a (leaf 2))

        c =
            hashed (Pair b b)

        _ =
            Debug.log "identity"
                [ consistent a
                , consistent b
                , consistent c
                , consistent (hashed (Leaf -7))
                , consistent (hashed (Mixed 2.5 'q' True "a string of more than thirty-two units, with a slot"))
                , consistent (hashed (Mixed -0.0 'z' False ""))
                , consistent (wide 1)
                , consistent (wide 2)
                , consistent (wrapped (Leaf 1))
                , TestHash.hash a == TestHash.hash (wrapped (Leaf 1))
                , TestHash.hash b == TestHash.hash (wrapped (Pair (wrapped (Leaf 1)) (leaf 2)))
                , TestHash.hash (wide 1) /= TestHash.hash (wide 2)
                ]

        _ =
            Debug.log "lists"
                [ consistent (named "n" 0)
                , consistent (named "n" 1)
                , consistent (named "n" 2)
                , consistent (named "n" 300)
                , consistent (tags 0)
                , consistent (tags 1)
                , consistent (tags 300)
                , consistent (hashed (Fields [] Nothing))
                , consistent (hashed (Fields (List.map (\i -> ( String.fromInt i, leaf i )) (List.range 1 200)) (Just "e")))
                , consistent (hashed (Recs (List.map (\i -> { k = "k", v = i, w = ( 'c', toFloat i ) }) (List.range 1 300))))
                , consistent (hashed (Recs [ { k = "", v = 0, w = ( 'x', -0.0 ) } ]))
                , -- past the 256-item budget the hashes agree, as the walker's do, and == decides
                  TestHash.hash (named "n" 300) == TestHash.hash (named "n" 299) && named "n" 300 /= named "n" 299
                ]

        _ =
            Debug.log "equality"
                [ a == leaf 1
                , a == wrapped (Leaf 1)
                , wrapped (Leaf 1) == a
                , a /= leaf 2
                , b == hashed (Pair (wrapped (Leaf 1)) (wrapped (Leaf 2)))
                , named "n" 300 == named "n" 300
                ]

        _ =
            Debug.log "values"
                [ value a == Leaf 1
                , value b == Pair (leaf 1) (leaf 2)
                , (case value (named "n" 2) of
                    Named s kids ->
                        s == "n" && List.map value kids == [ Leaf 1, Leaf 2 ]

                    _ ->
                        False
                  )
                ]

        _ =
            Debug.log "reviewed"
                [ hashed (value b) == b
                , value (hashed b) == b
                ]

        _ =
            Debug.log "toString"
                [ Debug.toString a == "Leaf 1"
                , Debug.toString (wide 3) == Debug.toString (value (wide 3))
                , Debug.toString [ a, wrapped (Leaf 1) ] == "[Leaf 1,Leaf 1]"
                ]

        long =
            String.repeat 10 "abcdef"

        longToo =
            String.concat (List.repeat 10 "abcdef")

        short =
            String.fromInt 12345

        _ =
            Debug.log "strings"
                [ TestHash.hash (hashed long) == TestHash.hash long
                , hashed long == hashed longToo
                , hashed long /= hashed (long ++ "!")
                , hashed short == hashed "12345"
                , value (hashed long) == long
                , Debug.toString (hashed long) == Debug.toString long
                , TestHash.hash ( hashed long, 1 ) == TestHash.hash ( hashed longToo, 1 )
                , List.map (hashed >> TestHash.hash) [ long, short ] == List.map TestHash.hash [ longToo, "12345" ]
                ]

        _ =
            Debug.log "show" (hashed (Pair a (hashed (Named "x" [ leaf 2 ]))))

        set =
            List.foldl (\h s -> Tuple.second (HashedSet.intern h s))
                HashedSet.empty
                [ a, wrapped (Leaf 1), leaf 2, b, hashed (Pair (leaf 1) (leaf 2)) ]

        _ =
            Debug.log "interned" (HashedSet.size set)

        many =
            List.map (\i -> hashed (Pair (leaf i) (named "m" (modBy 5 i)))) (List.range 1 100000)

        garbage =
            List.foldl (\i acc -> acc + List.length (List.range 1 (modBy 50 i))) 0 (List.range 1 20000)

        _ =
            Debug.log "afterGc"
                [ List.all consistent many
                , garbage > 0
                , List.map (value >> Debug.toString) (List.take 1 many) == [ "Pair (Leaf 1) (Named \"m\" [Leaf 1])" ]
                ]
    in
    ()
