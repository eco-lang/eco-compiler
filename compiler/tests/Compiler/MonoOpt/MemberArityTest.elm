module Compiler.MonoOpt.MemberArityTest exposing (suite)

{-| A call through a function value can be split into stages if its lambda set, the set of
functions the value can be, says how many arguments they take at once.
`Compiler.MonoOpt.MemberArity` reads that number off the type of the callee. An answer where the
functions differ, or where the set is not complete, would split a call in the wrong place.

Each test builds a function type with the annotation under test on its outermost arrow, and gives
it to `classify` or `setArity` with a hand-made table of member arities. `MemberArityRun.memberArities`, which
makes that table from a graph, is not tested here. The end-to-end programs `StageHintLoopTest` and
`StageHintOverApplyTest` in test/eco-mlir exercise it: they check for a stage hint of 1 in the MLIR.

The tests establish:

  - An unknown set, a set variable and a lower bound each get the class for a set that is not
    complete.
  - Two members that take one argument agree on 1, and `setArity` gives 1.
  - Members that take 1 and 2 disagree, and so does a single member with both arities.
  - A member with no entry makes the set unresolved with the reason `none`, and one with an
    `Unknown` entry with that entry's reason.
  - A kernel member takes as many arguments as the type has over all its stages, here 2. It agrees
    with a member that takes 2 and disagrees with one that takes 1.
  - An empty set is `SetEmpty`.
  - `setArity` gives nothing for members that disagree, an unresolved set, an empty set, an agreed
    arity of 0, and a type that is not a function.
  - "not loaded": what is not loaded is never taken for a member without an entry. `arities` asks for the
    closures of a member first, then for what the member stands for, then for its global. `classify` names every
    member that is missing, also when another one already leaves the set unresolved.

-}

import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.MonoOpt.MemberArity as MemberArity exposing (MemberArity(..), SetClass(..))
import Dict
import Expect
import Set exposing (Set)
import Test exposing (Test, describe, test)


{-| Returns `Int -> Int -> Int` as two one-parameter stages, with `anno` on the
outermost arrow.
-}
curried2 : Mono.LambdaSetAnno -> Mono.MonoType
curried2 anno =
    Mono.mFunction anno [ Mono.MInt ] (Mono.mFunction (Mono.LSet []) [ Mono.MInt ] Mono.MInt)


{-| The arities of the members the tests use. Member 5 is a kernel function and member 6 has no
known arity. Member 99, used in one test, has no entry.
-}
arities : Reads.MemberTable MemberArity
arities =
    Dict.fromList
        [ ( 1, Known (Set.singleton 1) )
        , ( 2, Known (Set.singleton 1) )
        , ( 3, Known (Set.singleton 2) )
        , ( 4, Known (Set.fromList [ 1, 2 ]) )
        , ( 5, KernelFlat )
        , ( 6, Unknown "define" )
        , ( 7, Known (Set.singleton 0) )
        ]
        |> Reads.membersFromAll (Reads.everything 0) "arities"


{-| Classifies `Int -> Int -> Int` with `anno` on its outermost arrow, against `arities`.
-}
classifyAnno : Mono.LambdaSetAnno -> Reads.Read SetClass
classifyAnno anno =
    MemberArity.classify arities (curried2 anno)


{-| The tests of `classify` and `setArity`.
-}
suite : Test
suite =
    describe "MemberArity"
        [ test "a top has no complete set" <|
            \_ -> classifyAnno Mono.topLegacy |> Expect.equal (Reads.Known (SetTop (Mono.topKindLabel 10)))
        , test "a set variable has no complete set" <|
            \_ -> classifyAnno (Mono.LVar 3) |> Expect.equal (Reads.Known SetVar)
        , test "a lower bound has no complete set" <|
            \_ -> classifyAnno (Mono.LPartial [ 1 ]) |> Expect.equal (Reads.Known SetPartial)
        , test "members taking one argument agree on 1" <|
            \_ -> classifyAnno (Mono.LSet [ 1, 2 ]) |> Expect.equal (Reads.Known (SetAgree 1))
        , test "setArity gives the agreed arity" <|
            \_ -> MemberArity.setArity arities (curried2 (Mono.LSet [ 1, 2 ])) |> Expect.equal (Reads.Known 1)
        , test "members with different arities disagree" <|
            \_ -> classifyAnno (Mono.LSet [ 1, 3 ]) |> Expect.equal (Reads.Known SetDisagree)
        , test "a member with two arities disagrees with itself" <|
            \_ -> classifyAnno (Mono.LSet [ 4 ]) |> Expect.equal (Reads.Known SetDisagree)
        , test "setArity gives nothing when members disagree" <|
            \_ -> MemberArity.setArity arities (curried2 (Mono.LSet [ 1, 3 ])) |> Expect.equal Reads.Absent
        , test "a member with no entry is unresolved" <|
            \_ -> classifyAnno (Mono.LSet [ 1, 99 ]) |> Expect.equal (Reads.Known (SetUnresolved "none"))
        , test "an Unknown member keeps its reason" <|
            \_ -> classifyAnno (Mono.LSet [ 6, 1 ]) |> Expect.equal (Reads.Known (SetUnresolved "define"))
        , test "setArity gives nothing for an unresolved set" <|
            \_ -> MemberArity.setArity arities (curried2 (Mono.LSet [ 6 ])) |> Expect.equal Reads.Absent
        , test "a kernel member takes the flattened type's arity" <|
            \_ -> classifyAnno (Mono.LSet [ 5 ]) |> Expect.equal (Reads.Known (SetAgree 2))
        , test "a kernel member agrees with a member taking as many" <|
            \_ -> classifyAnno (Mono.LSet [ 5, 3 ]) |> Expect.equal (Reads.Known (SetAgree 2))
        , test "a kernel member disagrees with a member taking fewer" <|
            \_ -> classifyAnno (Mono.LSet [ 5, 1 ]) |> Expect.equal (Reads.Known SetDisagree)
        , test "an empty set is SetEmpty" <|
            \_ -> classifyAnno (Mono.LSet []) |> Expect.equal (Reads.Known SetEmpty)
        , test "setArity gives nothing for an empty set" <|
            \_ -> MemberArity.setArity arities (curried2 (Mono.LSet [])) |> Expect.equal Reads.Absent
        , test "setArity gives nothing for an agreed arity of 0" <|
            \_ -> MemberArity.setArity arities (curried2 (Mono.LSet [ 7 ])) |> Expect.equal Reads.Absent
        , test "a non-function type has no complete set" <|
            \_ -> MemberArity.setArity arities Mono.MInt |> Expect.equal Reads.Absent
        , test "not loaded: a member's closures, then its origin, then its global" <|
            \_ ->
                [ arityOf Set.empty Set.empty Set.empty
                , arityOf Set.empty (Set.singleton 8) (Set.singleton globalKey)
                , arityOf (Set.singleton 8) Set.empty Set.empty
                , arityOf (Set.singleton 8) (Set.singleton 8) Set.empty
                , arityOf (Set.singleton 8) (Set.singleton 8) (Set.singleton globalKey)
                ]
                    |> Expect.equal
                        [ Err [ Reads.OfMember "closures" 8 ]
                        , Err [ Reads.OfMember "closures" 8 ]
                        , Err [ Reads.OfMember "origins" 8 ]
                        , Err [ Reads.OfGlobal "globals" globalKey ]
                        , Ok (Just (Known (Set.singleton 2)))
                        ]
        , test "a global with no specialization is noSpec, which is not the same as one that is not loaded" <|
            \_ ->
                answerOf (Reads.ofMember 8 (MemberArity.arities { sources | globals = Reads.globalsFromAll (Reads.everything 0) "globals" Dict.empty }))
                    |> Expect.equal (Ok (Just (Unknown "noSpec")))
        , test "not loaded: every missing member of a set is named" <|
            \_ ->
                answerOf (MemberArity.classify (Reads.membersLoadedOnly "arities" (Set.fromList [ 1, 6 ]) arities) (curried2 (Mono.LSet [ 1, 2, 6, 99 ])))
                    |> Expect.equal (Err [ Reads.OfMember "arities" 2, Reads.OfMember "arities" 99 ])
        , test "found when asked: every member gets the answer of the table, with and without rows, whatever is loaded" <|
            \_ ->
                let
                    -- Member 8 is a global, 9 is carried by closures, 10 is a constructor of no global, 11 an accessor, and 12 has no row at all.
                    full : MemberArity.Sources
                    full =
                        { closures = Reads.membersFromAll (Reads.everything 0) "closures" (Dict.singleton 9 (Set.fromList [ 1, 3 ]))
                        , origins =
                            Reads.membersFromAll (Reads.everything 0)
                                "origins"
                                (Dict.fromList [ ( 8, Mono.OriginGlobal home "f" ), ( 9, Mono.OriginGlobal home "f" ), ( 10, Mono.OriginCtor home "C" ), ( 11, Mono.OriginAccessor "x" ) ])
                        , globals = sources.globals
                        }

                    loadedOnly : Set Int -> Set Int -> Set ( String, String ) -> MemberArity.Sources
                    loadedOnly closures origins globals =
                        { closures = Reads.membersLoadedOnly "closures" closures full.closures
                        , origins = Reads.membersLoadedOnly "origins" origins full.origins
                        , globals = Reads.globalsLoadedOnly "globals" globals full.globals
                        }

                    cases : List MemberArity.Sources
                    cases =
                        [ full
                        , loadedOnly Set.empty Set.empty Set.empty
                        , loadedOnly (Set.fromList [ 8, 9 ]) Set.empty Set.empty
                        , loadedOnly (Set.fromList [ 8, 9, 10, 11, 12 ]) (Set.fromList [ 8, 10 ]) Set.empty
                        , loadedOnly (Set.fromList [ 8, 9, 10, 11, 12 ]) (Set.fromList [ 8, 9, 10, 11, 12 ]) (Set.singleton globalKey)
                        , { full | closures = Reads.membersExcept "closures" (Set.fromList [ 9, 12 ]) full.closures }
                        , { full | origins = Reads.membersNoneLoaded "origins" }
                        ]

                    answers : (MemberArity.Sources -> Reads.MemberTable MemberArity) -> List (List (Result (List Reads.Asked) (Maybe MemberArity)))
                    answers make =
                        List.map (\from -> List.map (\member -> answerOf (Reads.ofMember member (make from))) [ 8, 9, 10, 11, 12 ]) cases
                in
                answers MemberArity.aritiesWhenAsked
                    |> Expect.all
                        [ Expect.equal (answers MemberArity.arities)
                        , List.take 1
                            >> Expect.equal
                                [ [ Ok (Just (Known (Set.singleton 2)))
                                  , Ok (Just (Known (Set.fromList [ 1, 3 ])))
                                  , Ok (Just (Unknown "noSpec"))
                                  , Ok (Just (Known (Set.singleton 1)))
                                  , Ok Nothing
                                  ]
                                ]
                        ]
        , test "found when asked: a member that is left out of such a table is not loaded, and the others answer as before" <|
            \_ ->
                let
                    table : Reads.MemberTable MemberArity
                    table =
                        Reads.membersExcept "arities" (Set.singleton 8) (MemberArity.aritiesWhenAsked sources)
                in
                [ answerOf (Reads.ofMember 8 table), answerOf (Reads.ofMember 12 table), answerOf (Reads.ofMember 8 (Reads.membersLoadedOnly "kept" (Set.singleton 8) (MemberArity.aritiesWhenAsked sources))) ]
                    |> Expect.equal [ Err [ Reads.OfMember "arities" 8 ], Ok Nothing, Ok (Just (Known (Set.singleton 2))) ]
        ]


{-| Member 8 is a global whose only specialization takes two arguments. No closure carries it.
-}
sources : MemberArity.Sources
sources =
    { closures = Reads.membersFromAll (Reads.everything 0) "closures" Dict.empty
    , origins = Reads.membersFromAll (Reads.everything 0) "origins" (Dict.singleton 8 (Mono.OriginGlobal home "f"))
    , globals = Reads.globalsFromAll (Reads.everything 0) "globals" (Dict.singleton globalKey [ Ok 2 ])
    }


{-| The module of the global of `sources`.
-}
home : ModuleName.Canonical
home =
    ModuleName.Canonical ( "author", "project" ) "M"


{-| That global as the tables name it.
-}
globalKey : ( String, String )
globalKey =
    ( ModuleName.toComparableCanonical home, "f" )


{-| Returns the arity of member 8 when only these closures, origins and globals of `sources` are loaded.
-}
arityOf : Set Int -> Set Int -> Set ( String, String ) -> Result (List Reads.Asked) (Maybe MemberArity)
arityOf closures origins globals =
    MemberArity.arities
        { closures = Reads.membersLoadedOnly "closures" closures sources.closures
        , origins = Reads.membersLoadedOnly "origins" origins sources.origins
        , globals = Reads.globalsLoadedOnly "globals" globals sources.globals
        }
        |> Reads.ofMember 8
        |> answerOf


{-| Returns an answer in a form that can be compared: what to load, or what there is.
-}
answerOf : Reads.Read a -> Result (List Reads.Asked) (Maybe a)
answerOf answer =
    case answer of
        Reads.Known a ->
            Ok (Just a)

        Reads.Absent ->
            Ok Nothing

        Reads.NotLoaded miss ->
            Err (Reads.missed miss)
