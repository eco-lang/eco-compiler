module HashedViewTest exposing (main)

{-| Checks `Hash.hashed (Ctor ...)` where the constructor is built in place. Natively the
constructor's object then gets a _hash slot_, a word that holds its own hash, and its `Hashed` is a
_view_: the object's own address, marked, with no wrapper around it. Any other value without a slot
of its own, such as a nullary constructor, a primitive or a constructor built out of sight of the
call, is put in a wrapper by the kernel. A slot that disagreed with the runtime's hash of the plain
value, or a view that some reader did not recognise, would give a wrong `==` or a missed key.

The nodes hold Int, Float, Char, String and `Hashed` fields, a `List (Hashed _)`, a `List String`, a
list of tuples and a list of records. The lists have lengths between 0 and 300: the runtime's hash
reads at most 256 items, and some of these go past that. `Wide` has 30 fields, so that an extra
header word describing its fields stands before the slot.

  - `identity` and `lists`: the stored hash is the hash of the plain value
    (`TestHash.hash h == TestHash.hash (value h)`), and is the same for a view and a wrapper.
  - `equality`: `==` of two views, of a view and a wrapper in both orders, and of nodes that hold
    them.
  - `values`: `value` gives back the plain value.
  - `reviewed`: hashing the `value` of a `Hashed` again gives an equal `Hashed`, natively a view of
    the same object, and `value` undoes hashing a `Hashed`, which is put in a wrapper.
  - `toString` and `show`: `Debug.toString` and `Debug.log` print a `Hashed` as its value.
  - `strings`: `hashed` of a String. Natively a String of 32 units or more has a slot and is its own
    `Hashed`, and a short one such as `"12345"` is wrapped.
  - `interned`: a `HashedSet` counts views and wrappers of equal values as one.
  - `afterGc`: the stored hashes of 100,000 nodes still agree after many more allocations, which are
    meant to cause collections.

The Bools are the same on every backend.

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


{-| The values hashed. Their constructors differ in the kinds and the number of their fields.
-}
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


{-| Returns whether the stored hash of `h` is the runtime's hash of its plain value.
-}
consistent : Hashed Node -> Bool
consistent h =
    TestHash.hash h == TestHash.hash (value h)


{-| Returns the `Hashed` of a `Leaf` built in place.
-}
leaf : Int -> Hashed Node
leaf n =
    hashed (Leaf n)


{-| Returns the `Hashed` of a node the caller built. The constructor is meant to be out of sight of
the call, so that the kernel wraps the node.
-}
wrapped : Node -> Hashed Node
wrapped n =
    hashed n


{-| Returns the `Hashed` of a `Named` node with `k` leaves, numbered from 1.
-}
named : String -> Int -> Hashed Node
named s k =
    hashed (Named s (List.map leaf (List.range 1 k)))


{-| Returns the `Hashed` of a `Tags` node with a list of `k` Strings.
-}
tags : Int -> Hashed Node
tags k =
    hashed (Tags (List.map String.fromInt (List.range 1 k)) k)


{-| Returns the `Hashed` of a 30-field node whose first field is `i`.
-}
wide : Int -> Hashed Node
wide i =
    hashed (Wide i 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26 27 28 29 "wide")


{-| Runs the checks and logs one line for each group.
-}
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
                , -- they differ past the 256 items hashed: the hashes agree, == decides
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
