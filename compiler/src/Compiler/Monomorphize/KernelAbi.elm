module Compiler.Monomorphize.KernelAbi exposing
    ( KernelAbiMode(..), deriveKernelAbiMode
    , canTypeToMonoType_preserveVars, remapEcoVarsFresh
    , freeVarIds
    , sameTopLevelAbi, keepsUsePrimitives
    )

{-| A kernel function is implemented outside Elm, so it cannot be compiled again
for each type it is used at, as an Elm function is. This module supplies what
decides, for each reference to a kernel, which of its type variables are kept
boxed.

The _kernel ABI_ is the MonoType a kernel reference carries. A type variable
kept in it as `MVar _ CEcoValue` stands for a boxed value, whatever type the
call site supplies.

The rule rests on one distinction. A kernel whose canonical type has no type
variable (e.g. `Basics.modBy : Int -> Int -> Int`) has one signature, and its
ABI is its type after call-site substitution. A kernel with a type variable
(e.g. `List.cons : a -> List a -> List a`) has to serve many types with one
implementation, so its ABI turns each type variable into `MVar _ CEcoValue`. So
does that of any kernel of a module in
`Compiler.IR.Kernel.Abi.alwaysPolymorphicModules`. `deriveKernelAbiMode` makes
that choice and `canTypeToMonoType_preserveVars` builds the boxed ABI.

The exception is _suffix selection_: some kernels also have variants made for
`Int`, `Float` or `Char`, named with an `_Int`, `_Float` or `_Char` suffix.
`Compiler.IR.Kernel.Abi.suffixSelectingKernels` lists the kernels whose
references may keep the concrete call-site type, so that the variant can be
picked. How the mode and that set combine is decided by the two engines
(`Compiler.Monomorphize.Subst.Specialize.deriveKernelAbiType` and the kernel ABI
derivation in `Compiler.Monomorphize.Solver.Translate`), not here.

The rest of the module is support, such as finding the free type variables of a
canonical type and renumbering the boxed variables of an ABI. The tables of
kernels, and the test for a type variable, are in `Compiler.IR.Kernel.Abi`, so
that the passes before monomorphization can use them.

Choosing the symbol and the MLIR types with which a kernel is called is the job
of `Compiler.GenerateMlir.KernelAbi`. It can still pick a variant that takes or
returns a raw value where the type here is a boxed variable.


# ABI Mode Selection

@docs KernelAbiMode, deriveKernelAbiMode


# Type Converters

@docs canTypeToMonoType_preserveVars, remapEcoVarsFresh


# ABI Shape

@docs sameTopLevelAbi, keepsUsePrimitives


# Free Type Variables

@docs freeVarIds

-}

import Compiler.Core.Id as Id
import Compiler.Core.Name exposing (Name)
import Compiler.Core.TypeIds exposing (MVarId)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Kernel.Abi as Abi
import Compiler.IR.Mono as Mono
import Compiler.Monomorphize.State exposing (MVarEnv)
import Data.Set as EverySet
import Dict
import Hash
import Maybe.Extra as Maybe
import Set exposing (Set)



-- ============================================================================
-- ABI MODE
-- ============================================================================


{-| How a kernel's ABI is derived from its type.

`UseSubstitution` gives the kernel its type with the call-site substitution
applied. It is for a kernel whose type has no type variable.

`PreserveVars` turns each type variable into `MVar _ CEcoValue`, unless the
suffix-selection exception described in the module docstring applies.

-}
type KernelAbiMode
    = UseSubstitution
    | PreserveVars


{-| Returns the ABI mode for the kernel `( home, name )` with canonical type
`canFuncType`: `PreserveVars` when `home` is in
`Compiler.IR.Kernel.Abi.alwaysPolymorphicModules` or the type has any free type
variable, and `UseSubstitution` otherwise. The kernel's name is not consulted.
-}
deriveKernelAbiMode : ( String, String ) -> Can.Type MVarId -> KernelAbiMode
deriveKernelAbiMode ( home, _ ) canFuncType =
    if EverySet.member List.singleton home Abi.alwaysPolymorphicModules then
        PreserveVars

    else if not (Abi.hasAnyFreeVar canFuncType) then
        UseSubstitution

    else
        PreserveVars



-- ============================================================================
-- ABI SHAPE
-- ============================================================================


{-| Returns whether two kernel types cross the call boundary alike: the same
number of arguments over all stages, and at each argument and the final result
the same one of `Int`, `Float` and `Char`, or none of them in either type. A
`number` variable counts as `Int`. Types inside an argument or result are not
compared.
-}
sameTopLevelAbi : Mono.MonoType -> Mono.MonoType -> Bool
sameTopLevelAbi a b =
    let
        ( argsA, resultA ) =
            Mono.decomposeFunctionType a

        ( argsB, resultB ) =
            Mono.decomposeFunctionType b
    in
    List.length argsA
        == List.length argsB
        && List.all identity (List.map2 samePrimitiveSlot (resultA :: argsA) (resultB :: argsB))


{-| Returns whether a kernel's ABI type `abi` has the same primitive as its use
type `use` at each argument, and at the final result, where `use` has an `Int`,
`Float` or `Char`. Both types must also have the same number of arguments over
all stages.

A slot where `use` has any other type is not compared. That includes a `number`
variable, which may not have been resolved yet. Types inside an argument or
result are not compared either.

-}
keepsUsePrimitives : Mono.MonoType -> Mono.MonoType -> Bool
keepsUsePrimitives abi use =
    let
        ( abiArgs, abiResult ) =
            Mono.decomposeFunctionType abi

        ( useArgs, useResult ) =
            Mono.decomposeFunctionType use

        keeps abiSlot useSlot =
            case useSlot of
                Mono.MVar _ _ ->
                    True

                _ ->
                    primitiveSlot useSlot == 0 || primitiveSlot abiSlot == primitiveSlot useSlot
    in
    List.length abiArgs
        == List.length useArgs
        && List.all identity (List.map2 keeps (abiResult :: abiArgs) (useResult :: useArgs))


{-| Returns whether two top-level kernel slots cross as the same primitive.
-}
samePrimitiveSlot : Mono.MonoType -> Mono.MonoType -> Bool
samePrimitiveSlot x y =
    primitiveSlot x == primitiveSlot y


{-| Returns a number for the primitive that a top-level kernel slot of type `t`
crosses as: 1 for `Int` or a `number` variable, 2 for `Float`, 3 for `Char`, 0
for anything else.
-}
primitiveSlot : Mono.MonoType -> Int
primitiveSlot t =
    case t of
        Mono.MInt ->
            1

        Mono.MVar _ Mono.CNumber ->
            1

        Mono.MFloat ->
            2

        Mono.MChar ->
            3

        _ ->
            0



-- ============================================================================
-- FREE TYPE VARIABLES
-- ============================================================================


{-| Adds the type variables of `canType` that are not in `acc` to the front of
`acc`, each once, the one met last in a left-to-right walk of the type first.
-}
freeVarIds : Can.Type MVarId -> List MVarId -> List MVarId
freeVarIds canType acc =
    let
        seen =
            List.foldl (\id s -> Set.insert (Id.toComparable id) s) Set.empty acc
    in
    Tuple.first (freeVarIdsHelp canType ( acc, seen ))


{-| Walks `canType` left to right, adding each type variable whose id is not in
the set to the front of the list and to the set.
-}
freeVarIdsHelp : Can.Type MVarId -> ( List MVarId, Set Int ) -> ( List MVarId, Set Int )
freeVarIdsHelp canType (( acc, seen ) as pair) =
    case canType of
        Can.TVar mvarId ->
            let
                key =
                    Id.toComparable mvarId
            in
            if Set.member key seen then
                pair

            else
                ( mvarId :: acc, Set.insert key seen )

        Can.TLambda _ from to ->
            freeVarIdsHelp to (freeVarIdsHelp from pair)

        Can.TType _ _ args ->
            List.foldl (\a accPair -> freeVarIdsHelp a accPair) pair args

        Can.TRecord fields maybeExt ->
            let
                fieldPair =
                    Dict.foldl (\_ (Can.FieldType _ t) accPair -> freeVarIdsHelp t accPair) pair fields
            in
            case maybeExt of
                Just extId ->
                    let
                        extKey =
                            Id.toComparable extId

                        ( fieldAcc, fieldSeen ) =
                            fieldPair
                    in
                    if Set.member extKey fieldSeen then
                        fieldPair

                    else
                        ( extId :: fieldAcc, Set.insert extKey fieldSeen )

                Nothing ->
                    fieldPair

        Can.TTuple a b rest ->
            List.foldl (\t accPair -> freeVarIdsHelp t accPair) pair (a :: b :: Maybe.toList rest)

        Can.TUnit ->
            pair

        Can.TAlias _ _ _ (Can.Filled inner) ->
            freeVarIdsHelp inner pair

        Can.TAlias _ _ args (Can.Holey inner) ->
            let
                argPair =
                    List.foldl (\( _, t ) accPair -> freeVarIdsHelp t accPair) pair args
            in
            freeVarIdsHelp inner argPair



-- ============================================================================
-- TYPE CONVERTERS
-- ============================================================================


{-| Converts a canonical type to the boxed kernel ABI used under
`PreserveVars`: a type variable becomes `MVar id CEcoValue` with its own id.

A record's extension variable is dropped, and each arrow becomes a one-argument
function. An alias is replaced by its body. In a `Holey` body the alias's own
parameters are converted like any other type variable: the arguments are not put
in their place.
`Int`, `Float`, `Bool`, `Char`, `String` and `List` from `elm/core` become the
MonoTypes made for them. The environment is passed through unchanged.

-}
canTypeToMonoType_preserveVars : MVarEnv -> Can.Type MVarId -> ( Mono.MonoType, MVarEnv )
canTypeToMonoType_preserveVars env canType =
    case canType of
        Can.TVar mvarId ->
            ( Mono.MVar mvarId Mono.CEcoValue, env )

        Can.TLambda _ from to ->
            let
                ( fromMono, env1 ) =
                    canTypeToMonoType_preserveVars env from

                ( toMono, env2 ) =
                    canTypeToMonoType_preserveVars env1 to
            in
            ( Mono.mFunction Mono.topAbi [ fromMono ] toMono, env2 )

        Can.TType canonical name args ->
            convertTType canTypeToMonoType_preserveVars env canonical name args

        Can.TRecord fields _ ->
            let
                ( monoFields, env1 ) =
                    Dict.foldl
                        (\k (Can.FieldType _ t) ( acc, e ) ->
                            let
                                ( monoT, e1 ) =
                                    canTypeToMonoType_preserveVars e t
                            in
                            ( Dict.insert k monoT acc, e1 )
                        )
                        ( Dict.empty, env )
                        fields
            in
            ( Mono.mRecord monoFields, env1 )

        Can.TTuple a b rest ->
            let
                ( monoTypes, env1 ) =
                    Mono.tupleMapAccum
                        (\t e -> canTypeToMonoType_preserveVars e t)
                        env
                        (Mono.tupleOf a b rest)
            in
            ( Mono.mTuple monoTypes, env1 )

        Can.TUnit ->
            ( Mono.MUnit, env )

        Can.TAlias _ _ _ (Can.Filled inner) ->
            canTypeToMonoType_preserveVars env inner

        Can.TAlias _ _ _ (Can.Holey inner) ->
            canTypeToMonoType_preserveVars env inner


{-| Converts the type constructor `name` from module `canonical`, applied to
`args`, converting each argument with `convert` and threading the environment
through. A type of the package `elm/core` named `Int`, `Float`, `Bool`, `Char`
or `String`, or `List` with one argument, becomes the MonoType made for it,
whatever its module. Any other type becomes a custom type.
-}
convertTType : (MVarEnv -> Can.Type MVarId -> ( Mono.MonoType, MVarEnv )) -> MVarEnv -> ModuleName.Canonical -> Name -> List (Can.Type MVarId) -> ( Mono.MonoType, MVarEnv )
convertTType convert env canonical name args =
    let
        ( revMonoArgs, env1 ) =
            List.foldl
                (\t ( acc, e ) ->
                    let
                        ( monoT, e1 ) =
                            convert e t
                    in
                    ( monoT :: acc, e1 )
                )
                ( [], env )
                args

        monoArgs =
            List.reverse revMonoArgs

        isElmCore =
            case canonical of
                ModuleName.Canonical ( "elm", "core" ) _ ->
                    True

                _ ->
                    False
    in
    if isElmCore then
        case ( name, monoArgs ) of
            ( "Int", _ ) ->
                ( Mono.MInt, env1 )

            ( "Float", _ ) ->
                ( Mono.MFloat, env1 )

            ( "Bool", _ ) ->
                ( Mono.MBool, env1 )

            ( "Char", _ ) ->
                ( Mono.MChar, env1 )

            ( "String", _ ) ->
                ( Mono.MString, env1 )

            ( "List", [ inner ] ) ->
                ( Mono.mList inner, env1 )

            _ ->
                ( Mono.mCustom canonical name monoArgs, env1 )

    else
        ( Mono.mCustom canonical name monoArgs, env1 )


{-| Replaces every `MVar _ CEcoValue` in a kernel ABI with a fresh id (one per
distinct source id, sharing preserved), starting at `nextId0`, and returns the
next unused id.

Such a variable marks a place that is boxed. Under its source id it could be
found to be a `number` elsewhere in the program, and
`Compiler.Monomorphize.Prune` would then close it to `MInt`, a raw value. A
fresh id prevents that.

`CNumber` variables are left unchanged.

-}
remapEcoVarsFresh : MVarId -> Mono.MonoType -> ( Mono.MonoType, MVarId )
remapEcoVarsFresh nextId0 abiType =
    let
        go t ( mapping, nextId ) =
            case t of
                Mono.MVar mid Mono.CEcoValue ->
                    case Dict.get (Id.toComparable mid) mapping of
                        Just fresh ->
                            ( Mono.MVar fresh Mono.CEcoValue, ( mapping, nextId ) )

                        Nothing ->
                            ( Mono.MVar nextId Mono.CEcoValue
                            , ( Dict.insert (Id.toComparable mid) nextId mapping, Id.succ nextId )
                            )

                Mono.MVar _ _ ->
                    ( t, ( mapping, nextId ) )

                Mono.MFunction anno args r ->
                    let
                        ( args1, acc1 ) =
                            List.foldr
                                (\a ( accL, accS ) ->
                                    let
                                        ( a1, accS1 ) =
                                            go (Hash.value a) accS
                                    in
                                    ( a1 :: accL, accS1 )
                                )
                                ( [], ( mapping, nextId ) )
                                args

                        ( r1, acc2 ) =
                            go (Hash.value r) acc1
                    in
                    ( Mono.mFunction anno args1 r1, acc2 )

                Mono.MList e ->
                    let
                        ( e1, acc1 ) =
                            go (Hash.value e) ( mapping, nextId )
                    in
                    ( Mono.mList e1, acc1 )

                Mono.MTuple es ->
                    let
                        ( es1, acc1 ) =
                            Mono.tupleMapAccumR (\e s -> go (Hash.value e) s) ( mapping, nextId ) es
                    in
                    ( Mono.mTuple es1, acc1 )

                Mono.MCustom h n args ->
                    let
                        ( args1, acc1 ) =
                            List.foldr
                                (\a ( accL, accS ) ->
                                    let
                                        ( a1, accS1 ) =
                                            go (Hash.value a) accS
                                    in
                                    ( a1 :: accL, accS1 )
                                )
                                ( [], ( mapping, nextId ) )
                                args
                    in
                    ( Mono.mCustom h n args1, acc1 )

                Mono.MRecord fields ->
                    let
                        ( fields1, acc1 ) =
                            Dict.foldr
                                (\k v ( accD, accS ) ->
                                    let
                                        ( v1, accS1 ) =
                                            go (Hash.value v) accS
                                    in
                                    ( Dict.insert k v1 accD, accS1 )
                                )
                                ( Dict.empty, ( mapping, nextId ) )
                                fields
                    in
                    ( Mono.mRecord fields1, acc1 )

                _ ->
                    ( t, ( mapping, nextId ) )

        ( result, ( _, finalNext ) ) =
            go abiType ( Dict.empty, nextId0 )
    in
    ( result, finalNext )
