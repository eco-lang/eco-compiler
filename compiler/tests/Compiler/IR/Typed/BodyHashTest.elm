module Compiler.IR.Typed.BodyHashTest exposing (suite)

{-| The joint hash of one definition (`BodyHash.hashDefinition`), the `body` fact
of a spec's read set (plans/incremental-front-end-05-skip-global-phase.md, S1).

A definition `g` whose body is a reference to `h` is hashed in small programs
that differ in one thing each: an arrow id the body and `h`'s annotation share
or do not share, and the class of a type variable. Such a difference must show
in the hash. What must not show is which ids are used.

-}

import Compiler.Core.Annotation as A
import Compiler.Core.Id as Id
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Typed.BodyHash as BodyHash
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.TypeVars as Vars
import Data.Set as EverySet
import Dict
import Expect
import Test exposing (Test)


suite : Test
suite =
    Test.describe "BodyHash.hashDefinition"
        [ Test.test "an arrow shared by the body and a referenced annotation is told from two arrows" <|
            \_ ->
                hashOf (program (arrow 0) (arrow 0) noClass)
                    |> Expect.notEqual (hashOf (program (arrow 0) (arrow 1) noClass))
        , Test.test "which arrow ids are used does not show" <|
            \_ ->
                hashOf (program (arrow 0) (arrow 1) noClass)
                    |> Expect.equal (hashOf (program (arrow 5) (arrow 3) noClass))
        , Test.test "the class of a type variable that only the body mentions shows" <|
            \_ ->
                hashOf (program (var 0) unit (\_ -> Just Vars.Number))
                    |> Expect.notEqual (hashOf (program (var 0) unit noClass))
        , Test.test "which type variables are used does not show" <|
            \_ ->
                hashOf (program (var 0) (var 1) noClass)
                    |> Expect.equal (hashOf (program (var 7) (var 2) noClass))
        , Test.test "an open type variable inside an alias is met by every definition that uses the alias" <|
            \_ ->
                let
                    p : BodyHash.Program
                    p =
                        program (openAlias 4) unit noClass

                    ( first, memo ) =
                        BodyHash.hashDefinition p [] g BodyHash.noAliases

                    ( second, _ ) =
                        BodyHash.hashDefinition p [] g memo
                in
                ( Dict.size second.vars, second.hash )
                    |> Expect.equal ( 1, first.hash )
        ]


hashOf : BodyHash.Program -> ( Int, Int )
hashOf p =
    (Tuple.first (BodyHash.hashDefinition p [] g BodyHash.noAliases)).hash


{-| The program `g = h`: the reference has type `bodyType`, `h` is annotated with
`hType`, and `g` with the unit type.
-}
program : Can.Type TypeIds.MVarId -> Can.Type TypeIds.MVarId -> (TypeIds.MVarId -> Maybe Vars.SuperType) -> BodyHash.Program
program bodyType hType classOf =
    { node =
        \at ->
            if at == g then
                Just (TOpt.Define (TOpt.VarGlobal A.zero h (meta bodyType)) EverySet.empty (meta unit))

            else
                Nothing
    , annotation =
        \at ->
            Just
                (Can.Forall Dict.empty
                    (if at == h then
                        hType

                     else
                        unit
                    )
                )
    , classOf = classOf
    }


meta : Can.Type TypeIds.MVarId -> TOpt.Meta TypeIds.MVarId
meta t =
    { tipe = t, tvar = Nothing }


g : TOpt.Global
g =
    TOpt.Global ModuleName.basics "g"


h : TOpt.Global
h =
    TOpt.Global ModuleName.basics "h"


noClass : TypeIds.MVarId -> Maybe Vars.SuperType
noClass _ =
    Nothing


unit : Can.Type TypeIds.MVarId
unit =
    Can.TUnit


{-| The type variable whose id is `n` steps after the first.
-}
var : Int -> Can.Type TypeIds.MVarId
var n =
    Can.TVar (List.foldl (\_ i -> Id.succ i) TypeIds.firstMVarId (List.range 1 n))


{-| A function type whose arrow id is `n` steps after the first.
-}
arrow : Int -> Can.Type TypeIds.MVarId
arrow n =
    Can.TLambda (TypeIds.Arrow (List.foldl (\_ i -> Id.succ i) TypeIds.firstArrowId (List.range 1 n))) unit unit


{-| A use of an alias with no arguments whose expansion is a type variable that
the type checker left open.
-}
openAlias : Int -> Can.Type TypeIds.MVarId
openAlias n =
    Can.TAlias ModuleName.basics "Open" [] (Can.Filled (var n))
