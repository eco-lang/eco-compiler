module Compiler.IR.Typed.BodyHashTest exposing (suite)

{-| Tests `BodyHash.hashDefinition`, which hashes a definition together with the
annotations of the globals it refers to. The hash stands for the definition's
content from one build to the next. If it missed a difference, a changed
definition would look unchanged; if it depended on which ids the build handed
out, an unchanged one would look changed.

The fixture is a definition `g` whose body is a reference to `h`. The tests vary
the type of the reference, the annotation of `h` and the class of the type
variables.

What the tests establish:

  - The hash tells an arrow id shared by the body and `h`'s annotation from two
    different ids.
  - Two programs that differ only in which two arrow ids they use, or in which
    two type variables, have the same hash.
  - Giving the class `number` to a type variable that occurs only in the body
    changes the hash.
  - With a type variable inside the expansion of an alias, hashing `g` again with
    the memo of the first run gives the same hash, and `vars` still holds the
    variable.
  - With an alias whose expansion is written in another way than in a definition
    hashed before, the memo of that definition does not change the hash.

Among what is not tested: solver roots, source lambda ids, links, recursive
groups, and the `extras`, `refs`, `nodes` and `kernels` of a `Definition`.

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


{-| The tests of `hashDefinition`, on programs made by `program`.
-}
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
        , Test.test "how an alias was written in a definition hashed before does not show" <|
            \_ ->
                let
                    ( _, memo ) =
                        BodyHash.hashDefinition (program (closedAlias unit) unit noClass) [] g BodyHash.noAliases

                    p : BodyHash.Program
                    p =
                        program (closedAlias (closedAlias unit)) unit noClass
                in
                (Tuple.first (BodyHash.hashDefinition p [] g memo)).hash
                    |> Expect.equal (hashOf p)
        ]


{-| Returns the hash of `g` in `p`, computed with an empty memo.
-}
hashOf : BodyHash.Program -> ( Int, Int )
hashOf p =
    (Tuple.first (BodyHash.hashDefinition p [] g BodyHash.noAliases)).hash


{-| Returns the program `g = h`, in which the reference has type `bodyType`, `h`
is annotated with `hType`, and `g` with the unit type.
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


{-| Returns the `Meta` of an expression of type `t`, with no solver variable.
-}
meta : Can.Type TypeIds.MVarId -> TOpt.Meta TypeIds.MVarId
meta t =
    { tipe = t, tvar = Nothing }


{-| The definition that is hashed.
-}
g : TOpt.Global
g =
    TOpt.Global ModuleName.basics "g"


{-| The global that `g` refers to. It has an annotation and no node.
-}
h : TOpt.Global
h =
    TOpt.Global ModuleName.basics "h"


{-| Returns `Nothing`: no type variable has a super class.
-}
noClass : TypeIds.MVarId -> Maybe Vars.SuperType
noClass _ =
    Nothing


{-| The unit type.
-}
unit : Can.Type TypeIds.MVarId
unit =
    Can.TUnit


{-| Returns the type variable whose id is `n` steps after the first.
-}
var : Int -> Can.Type TypeIds.MVarId
var n =
    Can.TVar (List.foldl (\_ i -> Id.succ i) TypeIds.firstMVarId (List.range 1 n))


{-| Returns the type `() -> ()` with an arrow id `n` steps after the first.
-}
arrow : Int -> Can.Type TypeIds.MVarId
arrow n =
    Can.TLambda (TypeIds.Arrow (List.foldl (\_ i -> Id.succ i) TypeIds.firstArrowId (List.range 1 n))) unit unit


{-| Returns a use of an alias that has no arguments and whose expansion is the
type variable `var n`. It stands for an alias in whose expansion the type checker
left a variable open.
-}
openAlias : Int -> Can.Type TypeIds.MVarId
openAlias n =
    Can.TAlias ModuleName.basics "Open" [] (Can.Filled (var n))


{-| Returns an alias without arguments whose expansion is `inner`.
-}
closedAlias : Can.Type TypeIds.MVarId -> Can.Type TypeIds.MVarId
closedAlias inner =
    Can.TAlias ModuleName.basics "Closed" [] (Can.Filled inner)
