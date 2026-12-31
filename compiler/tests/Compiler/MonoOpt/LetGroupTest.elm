module Compiler.MonoOpt.LetGroupTest exposing (suite)

{-| Tests of `Compiler.MonoOpt.LetGroup.splitMutualRecGroup` on a chain of `let`s that binds the name of a member of the group again.

The members of a group find one another by name. A later function with the name of a member is another function, and what
it captures says nothing of the group. The tests establish that the group is found, with its own members, whatever
the later function is.

-}

import Compiler.Core.Name exposing (Name)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.MonoOpt.LetGroup as LetGroup
import Expect
import Test exposing (Test, describe, test)


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "Compiler.MonoOpt.LetGroup.splitMutualRecGroup"
        [ test "two functions that capture each other" <|
            \_ -> split "up" [ "down" ] (bind "down" [ "up" ] end) |> Expect.equal (Just ( 2, end ))
        , test "then a function with the name of the first" <|
            \_ ->
                split "up" [ "down" ] (bind "down" [ "up" ] (bind "up" [ "other" ] end))
                    |> Expect.equal (Just ( 2, bind "up" [ "other" ] end ))
        , test "then a function with the name of the second" <|
            \_ ->
                split "up" [ "down" ] (bind "down" [ "up" ] (bind "down" [ "other" ] end))
                    |> Expect.equal (Just ( 2, bind "down" [ "other" ] end ))
        , test "a function that captures itself is not in a group with a later one of its name" <|
            \_ -> split "up" [ "up" ] (bind "up" [ "up" ] end) |> Expect.equal Nothing
        ]


{-| Splits the chain that begins with a function of the given name and captures. Returns the number of members and what follows them.
-}
split : Name -> List Name -> Mono.MonoExpr -> Maybe ( Int, Mono.MonoExpr )
split name captures body =
    LetGroup.splitMutualRecGroup (function name captures) body
        |> Maybe.map (\( _, count, rest ) -> ( count, rest ))


end : Mono.MonoExpr
end =
    Mono.MonoLiteral (Mono.LInt 0) Mono.MInt


bind : Name -> List Name -> Mono.MonoExpr -> Mono.MonoExpr
bind name captures body =
    Mono.MonoLet (function name captures) body Mono.MInt


function : Name -> List Name -> Mono.MonoDef
function name captures =
    let
        tipe : Mono.MonoType
        tipe =
            Mono.mFunction (Mono.LTop 0) [ Mono.MInt ] Mono.MInt
    in
    Mono.MonoDef name
        (Mono.MonoClosure
            { lambdaId = Mono.AnonymousLambda ModuleName.list 0
            , srcLambda = Nothing
            , lssMember = Nothing
            , captures = List.map (\n -> ( n, Mono.MonoVarLocal n tipe, False )) captures
            , params = [ ( "i", Mono.MInt ) ]
            , closureKind = Nothing
            , captureAbi = Nothing
            }
            end
            tipe
        )
