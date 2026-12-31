module Compiler.GenerateMlir.BytesFusion.ScopeTest exposing (suite)

{-| Tests of `Compiler.GenerateMlir.BytesFusion.Scope`, which says what a local name stands for when bytes fusion looks through it.
Fusion that takes a name for the wrong variable encodes the wrong bytes, and nothing else notices.

The names `x`, `y` and `n` are bound in turn, and the expressions are single variables and lists of them. What the tests
establish:

  - "looking through a name": it gives the innermost binding's expression, nothing for a name bound in another way, nothing once
    a variable of the expression is bound anew, and the outer expression again in the scope from before the inner binding.
  - "the path of a destructuring" is given only while its root is the same variable.
  - "the variable a destructuring took apart" is given also after its name was bound anew, and is the one a `let` renamed.
  - "one variable": `isLocal` tells two variables of one name apart, and a `callback parameter` one from the other.
  - "closing an expression": a name bound since `enterFusion` is replaced by its expression, or bound around it where the
    expression binds the name itself. There is no result for a callback's parameter, for a name that stands for another
    variable by now, or for a name that cannot be looked through. A name that is compiled stays. A chain of forty bindings that each read
    the one before twice is closed without a copy, and refused as fast when a parameter is at its end.

Among what is not tested: lambda literals, which `close` treats apart.

-}

import Compiler.Core.Annotation as A
import Compiler.GenerateMlir.BytesFusion.Scope as Scope exposing (Scope)
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as MonoTraverse
import Expect
import Set
import Test exposing (Test, describe, test)


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "Compiler.GenerateMlir.BytesFusion.Scope"
        [ describe "looking through a name"
            [ test "the innermost binding counts" <|
                \_ -> Scope.empty |> Scope.bindLet "x" (int 1) |> Scope.bindLet "x" (int 2) |> Scope.letBound "x" |> Expect.equal (Just (int 2))
            , test "a parameter hides a let" <|
                \_ -> Scope.empty |> Scope.bindLet "x" (int 1) |> Scope.bindOther "x" |> Scope.letBound "x" |> Expect.equal Nothing
            , test "a destructuring hides a let" <|
                \_ -> Scope.empty |> Scope.bindLet "x" (int 1) |> Scope.bindDestructor (destructor "x" "p") |> Scope.letBound "x" |> Expect.equal Nothing
            , test "the scope from before is unchanged" <|
                \_ ->
                    let
                        outer : Scope
                        outer =
                            Scope.bindLet "x" (int 1) Scope.empty
                    in
                    ( Scope.letBound "x" (Scope.bindLet "x" (int 2) outer), Scope.letBound "x" outer )
                        |> Expect.equal ( Just (int 2), Just (int 1) )
            , test "a variable of the expression that is bound anew" <|
                \_ -> Scope.empty |> Scope.bindLet "n" (int 1) |> Scope.bindLet "x" (var "n") |> Scope.bindOther "n" |> Scope.letBound "x" |> Expect.equal Nothing
            , test "a variable from outside the scope that is bound anew" <|
                \_ -> Scope.empty |> Scope.bindLet "x" (var "n") |> Scope.bindOther "n" |> Scope.letBound "x" |> Expect.equal Nothing
            , test "another name bound since" <|
                \_ -> Scope.empty |> Scope.bindLet "x" (var "n") |> Scope.bindOther "y" |> Scope.letBound "x" |> Expect.equal (Just (var "n"))
            ]
        , describe "the path of a destructuring"
            [ test "with its root as it was" <|
                \_ -> Scope.empty |> Scope.bindOther "p" |> Scope.bindDestructor (destructor "x" "p") |> Scope.pathOf "x" |> Expect.equal (Just (root "p"))
            , test "with its root bound anew" <|
                \_ -> Scope.empty |> Scope.bindOther "p" |> Scope.bindDestructor (destructor "x" "p") |> Scope.bindOther "p" |> Scope.pathOf "x" |> Expect.equal Nothing
            ]
        , describe "the variable a destructuring took apart"
            [ test "is known after its name was bound anew" <|
                \_ ->
                    let
                        outer : Scope
                        outer =
                            Scope.bindOther "p" Scope.empty
                    in
                    outer
                        |> Scope.bindDestructor (destructor "x" "p")
                        |> Scope.bindOther "p"
                        |> Scope.partOf "x"
                        |> Expect.equal (Just ( root "p", Scope.local "p" outer ))
            , test "is found through a let" <|
                \_ ->
                    let
                        outer : Scope
                        outer =
                            Scope.bindOther "p" Scope.empty
                    in
                    outer
                        |> Scope.bindLet "y" (var "p")
                        |> Scope.bindDestructor (destructor "x" "y")
                        |> Scope.partOf "x"
                        |> Expect.equal (Just ( root "y", Scope.local "p" outer ))
            ]
        , describe "one variable"
            [ test "two variables of one name" <|
                \_ ->
                    let
                        outer : Scope
                        outer =
                            Scope.bindOther "x" Scope.empty

                        inner : Scope
                        inner =
                            Scope.bindOther "x" outer
                    in
                    ( Scope.isLocal outer (Scope.local "x" outer) "x", Scope.isLocal inner (Scope.local "x" outer) "x" )
                        |> Expect.equal ( True, False )
            , test "the parameters of nested callbacks" <|
                \_ ->
                    let
                        outer : Scope
                        outer =
                            Scope.bindParameter "n" Scope.empty
                    in
                    Scope.parameter "n" (Scope.bindParameter "n" outer)
                        |> Expect.notEqual (Scope.parameter "n" outer)
            ]
        , describe "closing an expression"
            [ test "a name bound since is replaced" <|
                \_ -> fusion |> Scope.bindLet "x" (var "y") |> close (var "x") |> Expect.equal (Just (var "y"))
            , test "also through a second one" <|
                \_ -> fusion |> Scope.bindLet "n" (int 3) |> Scope.bindLet "x" (var "n") |> close (list [ var "x", var "n" ]) |> Expect.equal (Just (list [ int 3, int 3 ]))
            , test "a name bound before stays" <|
                \_ -> fusion |> close (var "y") |> Expect.equal (Just (var "y"))
            , test "the parameter of a callback" <|
                \_ -> fusion |> Scope.bindParameter "x" |> close (var "x") |> Expect.equal Nothing
            , test "a name that cannot be looked through" <|
                \_ -> fusion |> Scope.bindOther "x" |> close (var "x") |> Expect.equal Nothing
            , test "a name whose expression reads one bound anew" <|
                \_ -> fusion |> Scope.bindLet "x" (var "n") |> Scope.bindParameter "n" |> close (list [ var "x", var "n" ]) |> Expect.equal Nothing
            , test "a name whose expression reads one bound anew by a let" <|
                \_ -> fusion |> Scope.bindLet "n" (int 1) |> Scope.bindLet "x" (var "n") |> Scope.bindLet "n" (int 2) |> close (var "x") |> Expect.equal Nothing
            , test "a name whose expression reads one from outside bound anew by a let" <|
                \_ -> fusion |> Scope.bindLet "x" (var "y") |> Scope.bindLet "y" (int 2) |> close (var "x") |> Expect.equal Nothing
            , test "an expression that binds the name again inside" <|
                \_ ->
                    let
                        binds : Mono.MonoExpr
                        binds =
                            list [ var "x", Mono.MonoLet (Mono.MonoDef "x" (int 5)) (var "x") Mono.MInt ]
                    in
                    fusion
                        |> Scope.bindLet "x" (int 1)
                        |> close binds
                        |> Expect.equal (Just (Mono.MonoLet (Mono.MonoDef "x" (int 1)) binds (Mono.mList Mono.MInt)))
            , test "a computed value read twice is computed once" <|
                \_ ->
                    fusion
                        |> Scope.bindLet "x" (list [ int 1 ])
                        |> close (list [ var "x", var "x" ])
                        |> Expect.equal (Just (Mono.MonoLet (Mono.MonoDef "x" (list [ int 1 ])) (list [ var "x", var "x" ]) (Mono.mList Mono.MInt)))
            , test "a long chain is not copied" <|
                \_ -> doubling fusion |> close (var "a40") |> Maybe.map size |> Expect.equal (Just 159)
            , test "a long chain that starts from a parameter" <|
                \_ -> fusion |> Scope.bindParameter "a0" |> doubling |> close (var "a40") |> Expect.equal Nothing
            , test "a compiled name stays" <|
                \_ -> Scope.enterFusion (Set.singleton "x") Scope.empty |> Scope.bindLet "x" (int 1) |> close (var "x") |> Expect.equal (Just (var "x"))
            , test "an expression that binds the name read by the replacement" <|
                \_ ->
                    let
                        binds : Mono.MonoExpr
                        binds =
                            Mono.MonoLet (Mono.MonoDef "y" (int 5)) (list [ var "x", var "y" ]) (Mono.mList Mono.MInt)
                    in
                    fusion
                        |> Scope.bindLet "x" (var "y")
                        |> close binds
                        |> Expect.equal (Just (Mono.MonoLet (Mono.MonoDef "x" (var "y")) binds (Mono.mList Mono.MInt)))
            ]
        ]


{-| The scope at the place of a fused decoder, with `y` bound around it.
-}
fusion : Scope
fusion =
    Scope.empty |> Scope.bindOther "y" |> Scope.enterFusion Set.empty


{-| Binds `a1` to `a40`, each to a list with the one before twice.
-}
doubling : Scope -> Scope
doubling scope =
    List.foldl
        (\i -> Scope.bindLet ("a" ++ String.fromInt i) (list (List.repeat 2 (var ("a" ++ String.fromInt (i - 1))))))
        scope
        (List.range 1 40)


{-| Returns the number of expressions in `expr`, itself included.
-}
size : Mono.MonoExpr -> Int
size =
    MonoTraverse.foldExpr (\_ n -> n + 1) 0


close : Mono.MonoExpr -> Scope -> Maybe Mono.MonoExpr
close expr scope =
    Scope.close scope expr


int : Int -> Mono.MonoExpr
int n =
    Mono.MonoLiteral (Mono.LInt n) Mono.MInt


var : String -> Mono.MonoExpr
var name =
    Mono.MonoVarLocal name Mono.MInt


list : List Mono.MonoExpr -> Mono.MonoExpr
list items =
    Mono.MonoList A.zero items (Mono.mList Mono.MInt)


root : String -> Mono.MonoPath
root name =
    Mono.MonoRoot name Mono.MInt


destructor : String -> String -> Mono.MonoDestructor
destructor name from =
    Mono.MonoDestructor name (root from) Mono.MInt
