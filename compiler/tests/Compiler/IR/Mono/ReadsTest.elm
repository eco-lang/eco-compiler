module Compiler.IR.Mono.ReadsTest exposing (suite)

{-| A pass that takes "not loaded" for "the program has no such thing" writes wrong code without an
error. `Compiler.IR.Mono.Reads` keeps the two apart. The tests use a table of four specializations, `a`,
nothing, `c` and `d`, and a set of 1 and 3.

What the tests establish:

  - "whole table": what a table made from the whole program does not have is absent, also beyond its end.
  - "part of a table": what is not loaded is not absent, also where the whole table has nothing, and beyond
    its end. The answer names the table and the specialization.
  - "derived table": what is absent or not loaded stays so. A derived entry that asks for something
    else that is not loaded names that, and not itself.
  - "whole set", "part of a set": the same for a set.
  - "only what a slice asked for": a table restricted to that has nothing else loaded, and what was asked of another table does
    not count. `inSlice` and `lambdaInSlice` answer for what was asked for.
  - "nothing loaded": a table that has loaded nothing says so for every specialization.
  - "beyond the end of a part": a specialization that was added after the program was counted is not loaded, also when all
    that were counted are, and also in a derived table.
  - "table by closure": the same as for a table by specialization.
  - "rows of all", "count": only entries that are there come and count.
  - "settle": a result with notes is not given out. The notes come once each, in order.

-}

import Array
import Compiler.IR.Mono.Reads as Reads
import Data.BitSet as BitSet exposing (BitSet)
import Dict
import Expect
import Set
import Test exposing (Test, describe, test)


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "Compiler.IR.Mono.Reads"
        [ test "whole table" <|
            \_ ->
                List.map (\k -> shown (Reads.ofSpec k table)) [ 0, 1, 2, 3, 4 ]
                    |> Expect.equal [ "a", "absent", "c", "d", "absent" ]
        , test "part of a table" <|
            \_ ->
                List.map (\k -> shown (Reads.ofSpec k (Reads.loadedOnly some table))) [ 0, 1, 2, 3, 4 ]
                    |> Expect.equal [ "a", "absent", "not loaded: letters of specialization 2", "not loaded: letters of specialization 3", "not loaded: letters of specialization 4" ]
        , test "derived table" <|
            \_ ->
                let
                    withNext : Int -> String -> Reads.Read String
                    withNext k letter =
                        case Reads.ofSpec (k + 2) (Reads.loadedOnly some table) of
                            Reads.Known next ->
                                Reads.Known (letter ++ next)

                            Reads.Absent ->
                                Reads.Known letter

                            Reads.NotLoaded miss ->
                                Reads.NotLoaded miss
                in
                ( List.map (\k -> shown (Reads.ofSpec k (Reads.derive withNext (Reads.loadedOnly some table)))) [ 0, 1, 3, 4 ]
                , List.map (\k -> shown (Reads.ofSpec k (Reads.derive (\_ letter -> Reads.Known (letter ++ "!")) table))) [ 0, 1, 4 ]
                )
                    |> Expect.equal
                        ( [ "not loaded: letters of specialization 2", "absent", "not loaded: letters of specialization 3", "not loaded: letters of specialization 4" ]
                        , [ "a!", "absent", "absent" ]
                        )
        , test "whole set" <|
            \_ ->
                List.map (\k -> isIn (Reads.has k set)) [ 0, 1, 3, 900 ]
                    |> Expect.equal [ "absent", "in", "in", "absent" ]
        , test "part of a set" <|
            \_ ->
                List.map (\k -> isIn (Reads.has k (Reads.setLoadedOnly some set))) [ 0, 1, 3, 900 ]
                    |> Expect.equal [ "absent", "in", "not loaded: odd of specialization 3", "not loaded: odd of specialization 900" ]
        , test "only what a slice asked for" <|
            \_ ->
                let
                    asks : Reads.Asks
                    asks =
                        Reads.noAsks |> Reads.withAsks [ Reads.OfSpec "letters" 1, Reads.OfSpec "others" 2 ] |> Reads.withAsks [ Reads.OfSpec "letters" 0, Reads.OfLambda "names" 7 ]

                    names : Reads.LambdaTable String
                    names =
                        Reads.lambdasOnlyAsked "names" "unit" asks (Reads.lambdasFromAll (Reads.everything 0) "names" (Dict.fromList [ ( 7, "seven" ), ( 8, "eight" ) ]))
                in
                ( List.map (\k -> shown (Reads.ofSpec k (Reads.onlyAsked "unit" asks table))) [ 0, 1, 2, 4 ]
                , List.map (\k -> shown (Reads.ofLambda k names)) [ 7, 8, 9 ]
                , ( Reads.countAsks asks, List.map (\k -> Reads.inSlice k (Reads.onlyAsked "unit" asks table)) [ 0, 1 ], Reads.lambdaInSlice 7 names )
                )
                    |> Expect.equal
                        ( [ "a", "absent", "not loaded: letters of specialization 2", "not loaded: letters of specialization 4" ]
                        , [ "seven", "not loaded: names of closure 8", "not loaded: names of closure 9" ]
                        , ( 4, [ Just "a", Nothing ], Just "seven" )
                        )
        , test "nothing loaded" <|
            \_ ->
                shown (Reads.ofSpec 0 (Reads.noneLoaded "letters"))
                    |> Expect.equal "not loaded: letters of specialization 0"
        , test "table by closure" <|
            \_ ->
                let
                    names : Reads.LambdaTable String
                    names =
                        Reads.lambdasFromAll (Reads.everything 0) "names" (Dict.fromList [ ( 5, "f" ), ( 7, "g" ) ])

                    part : Reads.LambdaTable String
                    part =
                        Reads.lambdasLoadedOnly "closure symbol" (Set.fromList [ 5, 6 ]) names
                in
                ( List.map (\k -> shown (Reads.ofLambda k names)) [ 5, 6, 7 ], List.map (\k -> shown (Reads.ofLambda k part)) [ 5, 6, 7 ] )
                    |> Expect.equal ( [ "f", "absent", "g" ], [ "f", "absent", "not loaded: closure symbol of closure 7" ] )
        , test "the rows of a part" <|
            \_ ->
                let
                    rows : Reads.Loaded -> Reads.SpecTable String
                    rows loaded =
                        Reads.fromAll loaded "letters" (Array.fromList [ Just "a", Nothing, Nothing ])
                in
                [ Reads.onlySpecs 4 (bits [ 0, 1 ]), Reads.wholeOnly (Reads.onlySpecs 4 (bits [ 0, 1 ])), Reads.everything 4 ]
                    |> List.map (\loaded -> List.map (\k -> shown (Reads.ofSpec k (rows loaded))) [ 0, 1, 2, 3 ])
                    |> Expect.equal
                        [ [ "a", "absent", "not loaded: letters of specialization 2", "not loaded: letters of specialization 3" ]
                        , [ "not loaded: letters of specialization 0", "not loaded: letters of specialization 1", "not loaded: letters of specialization 2", "not loaded: letters of specialization 3" ]
                        , [ "a", "absent", "absent", "not loaded: letters of specialization 3" ]
                        ]
        , test "beyond the end of a part" <|
            \_ ->
                let
                    count : List Int -> Reads.SpecTable String
                    count loaded =
                        Reads.fromAll (Reads.onlySpecs 2 (bits loaded)) "letters" (Array.fromList [ Just "a", Just "b" ])
                in
                [ Reads.ofSpec 2 (count [ 0 ])
                , Reads.ofSpec 2 (Reads.derive (\_ letter -> Reads.Known letter) (count [ 0 ]))
                , Reads.ofSpec 5 (count [ 0, 1 ])
                ]
                    |> List.map shown
                    |> Expect.equal [ "not loaded: letters of specialization 2", "not loaded: letters of specialization 2", "not loaded: letters of specialization 5" ]
        , test "a set, members, globals and closures of a part" <|
            \_ ->
                let
                    part : Reads.Loaded
                    part =
                        Reads.onlySpecs 4 (bits [ 0, 1 ])
                in
                [ isIn (Reads.has 1 (Reads.setFromAll part "odd" (bits [ 1 ])))
                , isIn (Reads.has 3 (Reads.setFromAll part "odd" (bits [ 1 ])))
                , shown (Reads.ofMember 7 (Reads.membersFromAll part "members" (Dict.singleton 7 "x")))
                , shown (Reads.ofAccessor "f" (Reads.globalsFromAll part "globals" (Dict.singleton ( "", "f" ) "x")))
                , shown (Reads.ofLambda 7 (Reads.lambdasFromAll part "names" (Dict.singleton 7 "x")))
                , shown (Reads.ofLambda 8 (Reads.lambdasFromAll part "names" (Dict.singleton 7 "x")))
                ]
                    |> Expect.equal [ "in", "not loaded: odd of specialization 3", "not loaded: members of member 7", "not loaded: globals of  f", "x", "not loaded: names of closure 8" ]
        , test "cut twice" <|
            \_ ->
                [ isIn (Reads.has 2 (Reads.setNoneLoaded "odd" |> Reads.setLoadedOnly some))
                , isIn (Reads.has 1 (set |> Reads.setLoadedOnly (bits [ 0 ]) |> Reads.setLoadedOnly some))
                , shown (Reads.ofSpec 1 (table |> Reads.loadedOnly (bits [ 0 ]) |> Reads.loadedOnly some))
                , shown (Reads.ofMember 7 (Reads.membersFromAll (Reads.everything 0) "m" (Dict.singleton 7 "x") |> Reads.membersLoadedOnly "m" Set.empty |> Reads.membersLoadedOnly "m" (Set.singleton 7)))
                , shown (Reads.ofAccessor "f" (Reads.globalsFromAll (Reads.everything 0) "g" (Dict.singleton ( "", "f" ) "x") |> Reads.globalsLoadedOnly "g" Set.empty |> Reads.globalsLoadedOnly "g" (Set.singleton ( "", "f" ))))
                , shown (Reads.ofLambda 7 (Reads.lambdasFromAll (Reads.everything 0) "l" (Dict.singleton 7 "x") |> Reads.lambdasLoadedOnly "l" Set.empty |> Reads.lambdasLoadedOnly "l" (Set.singleton 7)))
                ]
                    |> List.map (String.startsWith "not loaded")
                    |> Expect.equal [ True, True, True, True, True, True ]
        , test "no rows of all from a part" <|
            \_ ->
                [ Reads.noneLoaded "letters"
                , Reads.loadedOnly some table
                , Reads.fromAll (Reads.everything 5) "letters" (Array.fromList [ Just "a" ])
                , Reads.fromAll (Reads.onlySpecs 1 (bits [])) "letters" (Array.fromList [ Nothing ])
                , Reads.onlyAsked "unit" Reads.noAsks table
                ]
                    |> List.map (Reads.completeRows >> Result.toMaybe)
                    |> Expect.equal [ Nothing, Nothing, Nothing, Nothing, Nothing ]
        , test "notes of a helper" <|
            \_ ->
                let
                    asked : Int -> Reads.Noted String
                    asked k =
                        case Reads.ofSpec k (Reads.loadedOnly some table) of
                            Reads.Known letter ->
                                Reads.known letter

                            Reads.Absent ->
                                Reads.known "-"

                            Reads.NotLoaded miss ->
                                Reads.withMiss miss (Reads.known "?")

                    two : Int -> Int -> Reads.Noted String
                    two j k =
                        asked j |> Reads.andNotes Reads.noNotes (\a notes -> asked k |> Reads.andNotes notes (\b after -> Reads.noted after (a ++ b)))
                in
                ( List.map settle [ two 0 1, two 2 0, two 0 2, Reads.map String.toUpper (asked 2) ]
                , Dict.empty |> Reads.keepWhole 0 (two 0 1) |> Reads.keepWhole 1 (two 0 2)
                )
                    |> Expect.equal
                        ( [ Ok "a-", Err [ Reads.OfSpec "letters" 2 ], Err [ Reads.OfSpec "letters" 2 ], Err [ Reads.OfSpec "letters" 2 ] ]
                        , Dict.singleton 0 "a-"
                        )
        , test "rows of all" <|
            \_ ->
                Reads.wholeRows table
                    |> Expect.equal [ ( 0, "a" ), ( 2, "c" ), ( 3, "d" ) ]
        , test "count" <|
            \_ ->
                Reads.countAll table
                    |> Expect.equal 3
        , test "settle" <|
            \_ ->
                let
                    asking : List Int -> Reads.Notes
                    asking ks =
                        List.foldl
                            (\k notes ->
                                case Reads.ofSpec k (Reads.loadedOnly some table) of
                                    Reads.Known _ ->
                                        notes

                                    Reads.Absent ->
                                        notes

                                    Reads.NotLoaded miss ->
                                        Reads.note miss notes
                            )
                            Reads.noNotes
                            ks
                in
                ( settle (Reads.noted (asking [ 0, 1 ]) "result")
                , settle (Reads.noted (asking [ 3, 0, 2, 3 ]) "result")
                )
                    |> Expect.equal ( Ok "result", Err [ Reads.OfSpec "letters" 2, Reads.OfSpec "letters" 3 ] )
        ]


{-| The table of the module docstring.
-}
table : Reads.SpecTable String
table =
    Reads.fromAll (Reads.everything 0) "letters" (Array.fromList [ Just "a", Nothing, Just "c", Just "d" ])


{-| The set of the module docstring.
-}
set : Reads.SpecSet
set =
    Reads.setFromAll (Reads.everything 0) "odd" (bits [ 1, 3 ])


{-| The specializations that the tests of a part have loaded.
-}
some : BitSet
some =
    bits [ 0, 1 ]


{-| Returns the set of these numbers.
-}
bits : List Int -> BitSet
bits =
    List.foldl BitSet.insertGrowing BitSet.empty


{-| Returns an answer as text.
-}
shown : Reads.Read String -> String
shown answer =
    case answer of
        Reads.Known letter ->
            letter

        Reads.Absent ->
            "absent"

        Reads.NotLoaded miss ->
            "not loaded: " ++ String.join ", " (List.map Reads.askedText (Reads.missed miss))


{-| Returns the answer of a set as text.
-}
isIn : Reads.Read () -> String
isIn answer =
    case answer of
        Reads.Known () ->
            "in"

        Reads.Absent ->
            shown Reads.Absent

        Reads.NotLoaded miss ->
            shown (Reads.NotLoaded miss)


{-| Returns the result, or, when something is not loaded, what to load.
-}
settle : Reads.Noted a -> Result (List Reads.Asked) a
settle result =
    case Reads.outcome result of
        Reads.Whole a ->
            Ok a

        Reads.ToLoad missing ->
            Err missing
