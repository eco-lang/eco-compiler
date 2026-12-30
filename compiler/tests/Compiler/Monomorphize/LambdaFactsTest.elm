module Compiler.Monomorphize.LambdaFactsTest exposing (suite)

{-| Tests what `Compiler.Monomorphize.LambdaFacts` says of the type of a specialization, from which it
is decided whether a lambda can be in two of them. If it left out something a user of the
specialization can choose, a lambda would be taken for the only one of its kind until another use
appears in the program.

The tests establish:

  - `homeType` finds nothing to choose in a type without functions, and in the type of a function whose
    result is a function, when the arrow of the result has no lambda set. With a set there, the type is
    `Unfixed`.
  - A type with a function in a parameter gives its parts, each with what the declared type says. Where a
    type variable of the result stands for a function, the parts after it are as the result is declared.
    Without a declared type, each part counts as declared with a function.
  - The type is `Unfixed` when it has a set variable, or a lambda that captures functions, but not when it
    has another member or an arrow of which nothing is known.
  - `widenResult` takes the sets from the arrows past the arity, and from no other, and only when no
    parameter of any stage and no final result has a function in it.

-}

import Compiler.Core.Id as Id
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Mono as Mono
import Compiler.Monomorphize.LambdaFacts as LambdaFacts
import Dict
import Expect
import Set
import Test exposing (Test, describe, test)


suite : Test
suite =
    describe "Compiler.Monomorphize.LambdaFacts"
        [ describe "homeType"
            [ found "a function of an Int" 1 (declare [ int ] int) (fn own [ Mono.MInt ] Mono.MInt) Nothing
            , found "a result without a set" 1 (declare [ int, int ] int) (fn own [ Mono.MInt ] (fn Mono.topWiden [ Mono.MInt ] Mono.MInt)) Nothing
            , found "a result with a set" 1 (declare [ int, int ] int) (fn own [ Mono.MInt ] (fn (Mono.LSet [ 7 ]) [ Mono.MInt ] Mono.MInt)) (Just Mono.Unfixed)
            , found "map"
                2
                (declare [ declare [ var a ] (var b), list (var a) ] (list (var b)))
                (fn own [ fn (Mono.LSet [ 7 ]) [ Mono.MInt ] Mono.MInt ] (fn own [ Mono.mList Mono.MInt ] (Mono.mList Mono.MInt)))
                (Just (Mono.Parts [ part True True [ a, b ], part False False [ a ], part False False [ b ] ]))
            , found "a type variable for a function"
                1
                (declare [ var a ] (var a))
                (fn own [ callback (Mono.LSet [ 7 ]) ] (Mono.mList (callback (Mono.LSet [ 7 ]))))
                (Just (Mono.Parts [ part True False [ a ], part True False [ a ] ]))
            , found "a result that is a function"
                2
                (declare [ var a ] (var a))
                (fn own [ callback (Mono.LSet [ 7 ]) ] (callback (Mono.LSet [ 7 ])))
                (Just (Mono.Parts [ part True False [ a ], part False False [ a ], part False False [ a ] ]))
            , test "no declared type" <|
                \_ ->
                    LambdaFacts.homeType signatures { arity = 1, declared = Nothing } (fn own [ callback (Mono.LSet [ 7 ]) ] Mono.MInt)
                        |> Expect.equal (Just (Mono.Parts [ part True True [], part False True [] ]))
            , found "a set variable" 1 (declare [ var a ] int) (fn own [ callback (Mono.LVar 1) ] Mono.MInt) (Just Mono.Unfixed)
            , found "a lambda that captures functions" 1 (declare [ var a ] int) (fn own [ callback (Mono.LSet [ 7, 8 ]) ] Mono.MInt) (Just Mono.Unfixed)
            , found "an unknown function" 1 (declare [ var a ] int) (fn own [ callback Mono.topWiden ] Mono.MInt) (Just (Mono.Parts [ part True False [ a ], part False False [] ]))
            ]
        , describe "widenResult"
            [ widened "past the arity"
                1
                (fn own [ Mono.MInt ] (callback (Mono.LSet [ 7 ])))
                (fn own [ Mono.MInt ] (callback Mono.topWiden))
            , unchanged "within the arity" 2 (fn own [ Mono.MInt ] (callback (Mono.LSet [ 7 ])))
            , unchanged "with a function in a parameter" 1 (fn own [ callback own ] (callback (Mono.LSet [ 7 ])))
            , unchanged "with a function in a later stage" 1 (fn own [ Mono.MInt ] (fn (Mono.LSet [ 7 ]) [ callback own ] Mono.MInt))
            , unchanged "with a function in the final result" 1 (fn own [ Mono.MInt ] (fn (Mono.LSet [ 7 ]) [ Mono.MInt ] (Mono.mList (callback own))))
            ]
        ]


found : String -> Int -> Can.Type TypeIds.MVarId -> Mono.MonoType -> Maybe Mono.HomeType -> Test
found name arity declared tipe expected =
    test name (\_ -> LambdaFacts.homeType signatures { arity = arity, declared = Just declared } tipe |> Expect.equal expected)


widened : String -> Int -> Mono.MonoType -> Mono.MonoType -> Test
widened name arity tipe expected =
    test name (\_ -> LambdaFacts.widenResult arity tipe |> Mono.toComparableMonoType |> Expect.equal (Mono.toComparableMonoType expected))


unchanged : String -> Int -> Mono.MonoType -> Test
unchanged name arity tipe =
    widened name arity tipe tipe


{-| Lambda 7 captures no function, and lambda 8 the function `k`.
-}
signatures : Dict.Dict Int (List String)
signatures =
    Dict.fromList [ ( 7, [] ), ( 8, [ "k" ] ) ]



-- ====== TYPES ======


{-| The set of the function's own arrows. Its member is no lambda.
-}
own : Mono.LambdaSetAnno
own =
    Mono.LSet [ 1 ]


fn : Mono.LambdaSetAnno -> List Mono.MonoType -> Mono.MonoType -> Mono.MonoType
fn =
    Mono.mFunction


{-| The type `Int -> Int` with the given set.
-}
callback : Mono.LambdaSetAnno -> Mono.MonoType
callback anno =
    fn anno [ Mono.MInt ] Mono.MInt


part : Bool -> Bool -> List TypeIds.MVarId -> Mono.TypePart
part arrow declaredArrow vars =
    { arrow = arrow, declaredArrow = declaredArrow, vars = Set.fromList (List.map Id.toComparable vars) }


a : TypeIds.MVarId
a =
    TypeIds.firstMVarId


b : TypeIds.MVarId
b =
    Id.succ a


int : Can.Type TypeIds.MVarId
int =
    Can.TType ModuleName.basics "Int" []


list : Can.Type TypeIds.MVarId -> Can.Type TypeIds.MVarId
list t =
    Can.TType ModuleName.list "List" [ t ]


var : TypeIds.MVarId -> Can.Type TypeIds.MVarId
var =
    Can.TVar


declare : List (Can.Type TypeIds.MVarId) -> Can.Type TypeIds.MVarId -> Can.Type TypeIds.MVarId
declare args result =
    List.foldr (Can.TLambda Can.noArrow) result args
