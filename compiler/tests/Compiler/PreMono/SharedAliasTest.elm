module Compiler.PreMono.SharedAliasTest exposing (suite)

{-| Tests of how `Compiler.PreMono.AssignMVarIds` rewrites an alias without
arguments that occurs more than once.

One rewritten copy serves every occurrence of such an alias, unless its type
holds an arrow: each arrow occurrence needs an `ArrowId` of its own (LSS\_027),
so an alias of a function type, or of a record holding one, is rewritten again
for each occurrence.

-}

import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.PreMono.AssignMVarIdsHelpers as AssignMVarIdsHelpers
import Dict
import Expect
import Test exposing (Test)


{-| The group "aliases without arguments in AssignMVarIds", with its tests.
-}
suite : Test
suite =
    Test.describe "aliases without arguments in AssignMVarIds"
        [ Test.test "an alias without arrows is the same type at each occurrence" <|
            \_ ->
                case assignPair (alias_ "Point" (record int)) of
                    ( first, second ) ->
                        Expect.all
                            [ \_ -> Expect.equal first second
                            , \_ -> Expect.equal (alias_ "Point" (record int)) first
                            ]
                            ()
        , Test.test "each occurrence of an alias of an arrow has an arrow id of its own" <|
            \_ ->
                assignPair (alias_ "Fn" (arrow int))
                    |> Tuple.mapBoth arrowIds arrowIds
                    |> expectDistinctArrows
        , Test.test "each occurrence of an alias of a record holding an arrow has an arrow id of its own" <|
            \_ ->
                assignPair (alias_ "Handlers" (record (alias_ "Fn" (arrow int))))
                    |> Tuple.mapBoth arrowIds arrowIds
                    |> expectDistinctArrows
        ]


{-| Expects one arrow in each of the two types, with different ids.
-}
expectDistinctArrows : ( List TypeIds.ArrowSlot, List TypeIds.ArrowSlot ) -> Expect.Expectation
expectDistinctArrows ids =
    case ids of
        ( [ TypeIds.Arrow first ], [ TypeIds.Arrow second ] ) ->
            Expect.notEqual first second

        _ ->
            Expect.fail "expected one arrow with an ArrowId in each occurrence"


{-| Assigns ids to a tuple holding `canType` twice, and returns the two.
-}
assignPair : Can.Type String -> ( Can.Type TypeIds.MVarId, Can.Type TypeIds.MVarId )
assignPair canType =
    case AssignMVarIdsHelpers.assignIdsToType (Can.TTuple canType canType Nothing) of
        ( Can.TTuple first second Nothing, _ ) ->
            ( first, second )

        _ ->
            Debug.todo "SharedAliasTest.assignPair: a tuple did not stay a tuple"


{-| The arrow slots of a type, in the order they appear.
-}
arrowIds : Can.Type TypeIds.MVarId -> List TypeIds.ArrowSlot
arrowIds canType =
    case canType of
        Can.TLambda slot from to ->
            slot :: arrowIds from ++ arrowIds to

        Can.TVar _ ->
            []

        Can.TType _ _ args ->
            List.concatMap arrowIds args

        Can.TRecord fields _ ->
            List.concatMap (\(Can.FieldType _ t) -> arrowIds t) (Dict.values fields)

        Can.TUnit ->
            []

        Can.TTuple a b rest ->
            arrowIds a ++ arrowIds b ++ Maybe.withDefault [] (Maybe.map arrowIds rest)

        Can.TAlias _ _ _ (Can.Holey t) ->
            arrowIds t

        Can.TAlias _ _ _ (Can.Filled t) ->
            arrowIds t


{-| An alias without arguments of a type.
-}
alias_ : String -> Can.Type id -> Can.Type id
alias_ name body =
    Can.TAlias ModuleName.basics name [] (Can.Holey body)


{-| A record whose one field has the given type.
-}
record : Can.Type id -> Can.Type id
record t =
    Can.TRecord (Dict.singleton "field" (Can.FieldType 0 t)) Nothing


{-| The function type from a type to itself, whose arrow has no identity yet.
-}
arrow : Can.Type id -> Can.Type id
arrow t =
    Can.tLambda t t


{-| The type `Int`.
-}
int : Can.Type id
int =
    Can.TType ModuleName.basics "Int" []
