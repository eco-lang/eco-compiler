module HashTest exposing (main)

{-| Checks that values which are equal by `==` have the same hash however they were built.
Otherwise a `SeqDict` could miss a key it holds. No hash number is pinned here, since they differ
between hosts and can differ between programs.

  - `strings` compares Strings built in different ways, and `forms` does so for joined pieces, a
    flat copy and a slice, with and without characters outside ASCII. The runtime hashes a String
    in blocks of units, so the lengths run from one unit to past the size of a block. The joined
    pieces are meant to be ropes of many short leaves.
  - `numbers` includes `0.0` and `-0.0`.
  - `structures` covers tuples, records, custom types of three shapes and lists.
  - `containers` covers a Dict and SeqDicts built by different operations.
  - `inRange` checks that three hashes lie from 0 to 2^32 - 1.

-}

-- CHECK: strings: [True,True,True,True]
-- CHECK: forms: [True,True]
-- CHECK: numbers: [True,True,True]
-- CHECK: structures: [True,True,True,True,True,True]
-- CHECK: containers: [True,True,True]
-- CHECK: inRange: True

import Dict
import SeqDict
import System
import Task
import TestHash


{-| A type with one constructor around an Int.
-}
type Id
    = Id Int


{-| A type of the shape of `Maybe`.
-}
type Opt
    = None
    | Some ( Int, Int )


{-| A type with a constant, a constructor with a Float field and one with a record field.
-}
type Shape
    = Dot
    | Circle Float
    | Box { w : Int, h : Int }


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| Returns whether `a` and `b` are equal and have the same hash.
-}
same : a -> a -> Bool
same a b =
    a == b && TestHash.sameHash a b


{-| Logs what the `CHECK` lines compare.
-}
report : () -> ()
report () =
    let
        _ =
            Debug.log "strings"
                [ same "hello world" ("hello " ++ "world")
                , same "hello world" (String.slice 1 12 "_hello world_")
                , same (String.repeat 3000 "ab") (String.concat (List.repeat 1500 "abab"))
                , same "" (String.left 0 "abc")
                ]

        -- k two-unit pieces, every 13th non-ASCII when `wide` (UTF-16 leaves among UTF-8 ones)
        pieces wide k =
            List.map
                (\i ->
                    String.fromInt (modBy 10 i)
                        ++ (if wide && modBy 13 i == 0 then
                                "\u{00E9}"

                            else
                                "x"
                           )
                )
                (List.range 1 k)

        -- `s`, a copy of it built from its Chars, and a slice of it out of a UTF-16 String
        formsOf s =
            let
                flat =
                    String.fromList (String.toList s)

                sliced =
                    String.slice 3 (3 + String.length s) ("ab\u{00E9}" ++ s ++ "xyz")
            in
            same s flat && same flat sliced

        -- every length: the joined pieces, and the same without their last unit
        allForms wide k =
            let
                joined =
                    String.concat (pieces wide k)
            in
            formsOf joined && formsOf (String.dropRight 1 joined)

        sizes =
            List.range 1 40 ++ [ 100, 70000 ]

        _ =
            Debug.log "forms" [ List.all (allForms False) sizes, List.all (allForms True) sizes ]

        _ =
            Debug.log "numbers" [ same 0.0 -0.0, same 42 (40 + 2), same 'x' (Char.fromCode 120) ]

        _ =
            Debug.log "structures"
                [ same ( 1, "a", 2.5 ) ( 0 + 1, "a", 5 / 2 )
                , same { a = 1, b = "x" } { b = "x", a = 1 }
                , same (Id 7) (Id (3 + 4))
                , same (Some ( 1, 2 )) (Some ( 1, 1 + 1 ))
                , same [ Dot, Circle 1.5, Box { w = 1, h = 2 } ] [ Dot, Circle (3 / 2), Box { h = 2, w = 1 } ]
                , same (List.range 1 300) (List.map identity (List.range 1 300))
                ]

        _ =
            Debug.log "containers"
                [ same (Dict.fromList [ ( 1, "a" ), ( 2, "b" ) ]) (Dict.fromList [ ( 2, "b" ), ( 1, "a" ) ])
                , same (SeqDict.fromList [ ( "k", 1 ) ]) (SeqDict.insert "k" 1 SeqDict.empty)
                , same (SeqDict.remove 2 (SeqDict.fromList [ ( 1, 1 ), ( 2, 2 ), ( 3, 3 ) ])) (SeqDict.fromList [ ( 1, 1 ), ( 3, 3 ) ])
                ]

        _ =
            Debug.log "inRange" (List.all (\h -> h >= 0 && h < 4294967296) (List.map TestHash.hash [ "a", "b", "" ]))
    in
    ()
