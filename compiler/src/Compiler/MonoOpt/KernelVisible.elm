module Compiler.MonoOpt.KernelVisible exposing
    ( KvSet, ofShapes, empty
    , isVisibleInstance, notFixed
    , isFixed, unknownNative
    , size, ctorList
    )

{-| Some kernels build custom values, or read the ones they are given, and rely on
how those are laid out. A pass that changes how a custom type is represented must
leave such a type alone. This module says which types those are.

A _kernel_ is a function or value implemented outside Elm, and a type is
_kernel-visible_ when a kernel is taken to depend on its layout. The compiler cannot
read a kernel, so the answer rests on the tables in `Compiler.IR.Kernel.Visibility`,
and is no better than they are.

`isFixed` answers for one type, from the type alone. The kernels that a program uses
have no part in it. If they had, a call added in one function would change the form of a
type in every other function of the program, and their code with it.

`ofShapes` makes the set for a program: its fixed types, and the types in the fields
of those. A field declared as a bare type variable is not followed, so a fixed type can be
in the set without what it holds. Of a function in a field only the parameters are followed.
A type that is in the set for a field alone should be in the tables too, since a program
without the fixed type would not have it in the set. `notFixed` finds such types.

The payloads of ports and the flags that a host gives need no place here. The runtime reads
and builds those values by the descriptions of their types (`Compiler.GenerateMlir.TypeTable`),
which say what form each type has.

@docs KvSet, ofShapes, empty
@docs isVisibleInstance, notFixed
@docs isFixed, unknownNative
@docs size, ctorList

-}

import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Kernel.Visibility as Visibility
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.Monomorphize.Analysis as Analysis
import Dict
import Hash
import Set exposing (Set)


{-| The kernel-visible types of one program. `ofShapes` makes one, and `empty` holds none.

It answers for a custom type at its type arguments, such as `Result Error Int`. Two types with
the same layout key (`Mono.layoutKeyOf`) count as the same type.

-}
type KvSet
    = KvSet { ctors : Set ( String, String ), instances : Mono.LayoutSet }


{-| The set in which no type is visible.
-}
empty : KvSet
empty =
    KvSet { ctors = Set.empty, instances = Mono.layoutSetEmpty }


{-| Returns the number of type constructors in the set.
-}
size : KvSet -> Int
size (KvSet kv) =
    Set.size kv.ctors


{-| Returns the type constructors in the set, each as its home module, written as
`ModuleName.toComparableCanonical` writes it, and its name.
-}
ctorList : KvSet -> List ( String, String )
ctorList (KvSet kv) =
    Set.toList kv.ctors


{-| Returns whether the custom type `t`, at its type arguments, is in the set.
-}
isVisibleInstance : KvSet -> Mono.MonoType -> Bool
isVisibleInstance (KvSet kv) t =
    Mono.layoutSetMember t kv.instances


{-| Returns the types of the set that are not fixed, but are in a field of a type that is. There
should be none. Such a type has the ordinary form in a program that has the fixed type, and maybe
another form in one that has not. It should be in `Visibility.fixedTypes`.
-}
notFixed : KvSet -> List Visibility.TypeRef
notFixed (KvSet kv) =
    Mono.layoutMapFoldl
        (\t () acc ->
            case t of
                Mono.MCustom home name _ ->
                    if isFixed t then
                        acc

                    else
                        ( ModuleName.toComparableCanonical home, name ) :: acc

                _ ->
                    acc
        )
        []
        kv.instances


{-| The set as built so far: the marked type constructors (`ctors`) and custom types
(`instances`). `seenField` holds the types that `fieldClosure` has already entered, which is
what ends the walk of a recursive type.
-}
type alias Acc =
    { ctors : Set ( String, String )
    , instances : Mono.LayoutSet
    , seenField : Mono.LayoutSet
    }


{-| Returns the kernel-visible types among the types of `ctorShapes`: each one that `isFixed` says
is fixed, with the types in its fields. `typeEnv` supplies the declarations of the custom types.
-}
ofShapes : TypeEnv.GlobalTypeEnv -> Mono.LayoutMap (List Mono.CtorShape) -> KvSet
ofShapes typeEnv ctorShapes =
    let
        env : Env
        env =
            { typeEnv = typeEnv, ctorShapes = ctorShapes }

        fixed : List Mono.MonoType
        fixed =
            Mono.layoutMapFoldl
                (\t _ acc ->
                    if isFixed t then
                        t :: acc

                    else
                        acc
                )
                []
                ctorShapes

        final : Acc
        final =
            List.foldl (fieldClosure env)
                { ctors = Set.empty, instances = Mono.layoutSetEmpty, seenField = Mono.layoutSetEmpty }
                fixed
    in
    KvSet { ctors = final.ctors, instances = final.instances }


{-| Returns whether kernels build or read values of the custom type `t` by its layout, in the
ordinary form. The answer follows from the type alone, and never from the program it is in.

These are the types of `Visibility.kernelOwned` and `Visibility.fixedTypes` at any type arguments,
and three at some only:

  - `Maybe ( Char, String )`, the result of `String.uncons`, whose calls the native back end
    recognises and rewrites (runtime/src/codegen/Passes/EcoUnconsFusion.cpp);
  - a `Result` whose error is `Json.Decode.Error`, which the Json kernels build;
  - `Result String (List Expectation)`, which elm-explorations/test's kernel builds.

No other `Maybe` is fixed. A kernel that takes or returns a `Maybe` of a number has the ordinary form
because such a `Maybe` always has it, and the others are built and read in the nullable form
(runtime/src/allocator/KernelMaybe.hpp).

-}
isFixed : Mono.MonoType -> Bool
isFixed t =
    case t of
        Mono.MCustom home name args ->
            let
                ref : Visibility.TypeRef
                ref =
                    ( ModuleName.toComparableCanonical home, name )
            in
            if ref == maybeRef then
                List.map Hash.value args == [ Mono.mTuple (Mono.T2 Mono.MChar Mono.MString) ]

            else if ref == ( "elm/core:Result", "Result" ) then
                case List.map Hash.value args of
                    [ error, value ] ->
                        isCustom ( "elm/json:Json.Decode", "Error" ) error
                            || (error == Mono.MString && isListOf ( "elm-explorations/test:Test.Expectation", "Expectation" ) value)

                    _ ->
                        False

            else
                Set.member ref Visibility.kernelOwned || Set.member ref fixedRefs

        _ ->
            False


{-| `Visibility.fixedTypes` as a set.
-}
fixedRefs : Set Visibility.TypeRef
fixedRefs =
    Set.fromList Visibility.fixedTypes


maybeRef : Visibility.TypeRef
maybeRef =
    ( "elm/core:Maybe", "Maybe" )


{-| Returns whether `t` is the custom type `ref`, at any type arguments.
-}
isCustom : Visibility.TypeRef -> Mono.MonoType -> Bool
isCustom ref t =
    case t of
        Mono.MCustom home name _ ->
            ( ModuleName.toComparableCanonical home, name ) == ref

        _ ->
            False


{-| Returns whether `t` is a list of the custom type `ref`.
-}
isListOf : Visibility.TypeRef -> Mono.MonoType -> Bool
isListOf ref t =
    case t of
        Mono.MList element ->
            isCustom ref (Hash.value element)

        _ ->
            False


{-| Returns, for each kernel function that `node` uses and for the effect manager it is a leaf of,
an error for the user if the tables of `Visibility` do not list it.

What it does with custom values is not known then, and no choice of their forms would be safe. The
check of the tables, test/scripts/check-kernel-visibility.py, keeps this from happening with the
packages this compiler was built with.

-}
unknownNative : Mono.MonoNode -> List String
unknownNative node =
    let
        ofExpr : Mono.MonoExpr -> List String -> List String
        ofExpr expr acc =
            case expr of
                Mono.MonoVarKernel _ _ home name _ ->
                    if Dict.member ( home, name ) Visibility.kernelUse || Set.member ( home, name ) unlistedRefs then
                        acc

                    else
                        unknown "kernel function" (home ++ "." ++ name) "the values it is given" :: acc

                _ ->
                    List.foldl ofExpr acc (Traverse.childrenOf expr)

        unknown : String -> String -> String -> String
        unknown kind name what =
            "The " ++ kind ++ " " ++ name ++ " is unknown to this version of eco, so I cannot tell how it reads " ++ what ++ ". Please report this."
    in
    case node of
        Mono.MonoManagerLeaf (ModuleName.Canonical ( author, project ) home) _ ->
            if Dict.member (ModuleName.toComparableCanonical (ModuleName.Canonical ( author, project ) home)) Visibility.managerUses then
                []

            else
                [ unknown "effect manager" (home ++ " of " ++ author ++ "/" ++ project) "your messages" ]

        Mono.MonoDefine expr _ ->
            ofExpr expr []

        Mono.MonoTailFunc _ expr _ ->
            ofExpr expr []

        Mono.MonoPortIncoming expr _ ->
            ofExpr expr []

        Mono.MonoPortOutgoing expr _ ->
            ofExpr expr []

        Mono.MonoCtor _ _ _ ->
            []

        Mono.MonoEnum _ _ _ _ ->
            []

        Mono.MonoExtern _ ->
            []


{-| The kernel functions of `Visibility.unlistedKernels`.
-}
unlistedRefs : Set ( String, String )
unlistedRefs =
    List.concatMap Tuple.second Visibility.unlistedKernels |> Set.fromList


{-| What the closure looks types up in: the declarations, and the graph's table of
constructor shapes.
-}
type alias Env =
    { typeEnv : TypeEnv.GlobalTypeEnv
    , ctorShapes : Mono.LayoutMap (List Mono.CtorShape)
    }


{-| Returns the constructor shapes of the custom type `t`, from the graph's table if
it holds `t`, and otherwise worked out from the declaration. It is `Nothing` when
there is no declaration either.
-}
shapesOf : Env -> Mono.MonoType -> Maybe (List Mono.CtorShape)
shapesOf env t =
    case Mono.layoutMapGet t env.ctorShapes of
        Just shapes ->
            Just shapes

        Nothing ->
            Analysis.ctorShapesOf env.typeEnv t


{-| Marks the custom type `t`, whose type constructor is `home`.`name`, without looking
inside it.
-}
addCtor : ModuleName.Canonical -> String -> Mono.MonoType -> Acc -> Acc
addCtor home name t acc =
    if ( ModuleName.toComparableCanonical home, name ) == maybeRef && not (isFixed t) then
        -- A `Maybe` in a field of a fixed type, whose form the kernels take from its type too.
        acc

    else
        { acc
            | ctors = Set.insert ( ModuleName.toComparableCanonical home, name ) acc.ctors
            , instances = Mono.layoutSetInsert t acc.instances
        }


{-| Marks `t` and what a kernel that builds or reads `t` is taken to see of it: the
fields of a custom type whose declared type is not a bare type variable, the
parts of a list, tuple or record, and the parameters of a function. The result
of a function is left out. A kernel-owned type is looked into like any other.
-}
fieldClosure : Env -> Mono.MonoType -> Acc -> Acc
fieldClosure env t acc =
    case t of
        Mono.MCustom home name _ ->
            if Mono.layoutSetMember t acc.seenField then
                acc

            else
                let
                    acc1 =
                        addCtor home name t { acc | seenField = Mono.layoutSetInsert t acc.seenField }
                in
                case shapesOf env t of
                        Just shapes ->
                            let
                                varFields =
                                    declaredVarFields env home name
                            in
                            List.foldl
                                (\shape a ->
                                    List.foldl
                                        (\( i, ft ) a2 ->
                                            if Set.member ( shape.name, i ) varFields then
                                                a2

                                            else
                                                fieldClosure env ft a2
                                        )
                                        a
                                        (List.indexedMap Tuple.pair shape.fieldTypes)
                                )
                                acc1
                                shapes

                        Nothing ->
                            acc1

        Mono.MList e ->
            fieldClosure env (Hash.value e) acc

        Mono.MTuple shape ->
            List.foldl (\child a -> fieldClosure env (Hash.value child) a) acc (Mono.tupleToList shape)

        Mono.MRecord fields ->
            Dict.foldl (\_ ft a -> fieldClosure env (Hash.value ft) a) acc fields

        Mono.MFunction _ params _ ->
            List.foldl (\child a -> fieldClosure env (Hash.value child) a) acc params

        _ ->
            acc


{-| Returns the constructor fields of the custom type `home`.`name` whose declared type
is a bare type variable, each as the constructor's name and the field's index. The set
is empty when there is no declaration.
-}
declaredVarFields : Env -> ModuleName.Canonical -> String -> Set ( String, Int )
declaredVarFields env home name =
    case Analysis.lookupUnion env.typeEnv home name of
        Just (Can.Union u) ->
            List.foldl
                (\(Can.Ctor c) acc ->
                    List.foldl
                        (\( i, argType ) a ->
                            case argType of
                                Can.TVar _ ->
                                    Set.insert ( c.name, i ) a

                                _ ->
                                    a
                        )
                        acc
                        (List.indexedMap Tuple.pair c.args)
                )
                Set.empty
                u.alts

        Nothing ->
            Set.empty
