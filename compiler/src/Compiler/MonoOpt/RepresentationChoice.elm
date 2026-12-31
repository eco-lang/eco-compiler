module Compiler.MonoOpt.RepresentationChoice exposing
    ( Facts, factsOfNode
    , Choices, choose, conflicts
    )

{-| Decides how the custom types of a program are represented: which are erased,
which are nullable and which are tagged unions (`Compiler.MonoOpt.EraseWrappers`,
`Compiler.MonoOpt.NullableMaybe`, `Compiler.MonoOpt.TaggedUnions`).

The decision about a type follows from the type: its constructors with their fields, and
whether kernels rely on how it is laid out (`Compiler.MonoOpt.KernelVisible.isFixed`). The
functions of the program have no part in it, so an edit of one cannot change the form of a type in
the others. `choose` gets the constructors of the program's types and no node.
`Compiler.MonoOpt.Representation` applies the decisions to the nodes.

A value can be recorded with two types, which is a _meet_
(`Compiler.Monomorphize.RepresentationMeets`). The decisions do not look at the meets: if
they did, a use of a type in one module would change how it is held in all others.
`conflicts` finds the meets for which the decisions then give two forms. There must be none.

@docs Facts, factsOfNode

@docs Choices, choose, conflicts

-}

import Compiler.Config as Config
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.MonoOpt.EraseWrappers as EraseWrappers
import Compiler.MonoOpt.KernelVisible as KernelVisible
import Compiler.MonoOpt.NullableMaybe as NullableMaybe
import Compiler.MonoOpt.TaggedUnions as TaggedUnions
import Compiler.Monomorphize.RepresentationMeets as RepresentationMeets
import Dict
import Hash
import Set


{-| What is needed of one node: its meets, which `conflicts` checks the decisions with, and the
constructor it is, if it is one.
-}
type alias Facts =
    { meets : RepresentationMeets.NodeFacts
    , ctor : Maybe EraseWrappers.CtorSpec
    }


{-| Returns the facts of a node, which are a function of the node alone.
-}
factsOfNode : Mono.MonoNode -> Facts
factsOfNode node =
    { meets = RepresentationMeets.factsOfNode node
    , ctor = EraseWrappers.ctorSpecOf node
    }


{-| The decisions, with what they were made from.

  - `plan` is the erasure, which erases nothing with `repr.eraseWrappers` off.
  - `nullable` are the nullable types, if `repr.nullableMaybe` is on.
  - `tagged` are the tagged unions, if `repr.taggedUnions` or `repr.census` is on.
  - `kernelVisible` are the kernel-visible types of the program as it is, from which the
    erasure was chosen.
  - `kernelVisibleErased` are those of the program with its types erased, from which the
    nullable types and the tagged unions were chosen. It is made from the erased types, since the
    erasure can turn a type into a fixed one: `Maybe W` with `type W = W ( Char, String )` becomes
    the `Maybe ( Char, String )` that `String.uncons` returns.

-}
type alias Choices =
    { plan : EraseWrappers.Plan
    , nullable : Maybe NullableMaybe.Choice
    , tagged : Maybe TaggedUnions.TagChoice
    , kernelVisible : KernelVisible.KvSet
    , kernelVisibleErased : KernelVisible.KvSet
    }


{-| Makes the decisions that `config` asks for about a program with the custom types of
`ctorShapes`. `ctors` has, by `SpecId`, the constructors that are nodes. They decide nothing: the
plan keeps those of the erased types.
-}
choose : Config.EcoConfig -> TypeEnv.GlobalTypeEnv -> Mono.LayoutMap (List Mono.CtorShape) -> Reads.SpecTable EraseWrappers.CtorSpec -> Choices
choose config typeEnv ctorShapes ctors =
    let
        kernelVisible : KernelVisible.KvSet
        kernelVisible =
            KernelVisible.ofShapes typeEnv ctorShapes

        plan : EraseWrappers.Plan
        plan =
            if config.repr.eraseWrappers then
                EraseWrappers.plan
                    { allowUnboxed = config.repr.eraseUnboxed }
                    kernelVisible
                    ctorShapes
                    ctors

            else
                EraseWrappers.planNothing ctorShapes ctors

        kernelVisibleErased : KernelVisible.KvSet
        kernelVisibleErased =
            if EraseWrappers.erasableIsEmpty plan.erasable then
                kernelVisible

            else
                KernelVisible.ofShapes typeEnv plan.ctorShapes

        -- The form of a type depends on the types in it, and never on a type that holds it. So the
        -- nullable types are chosen first, and the tagged unions among the rest.
        nullable : Maybe NullableMaybe.Choice
        nullable =
            if config.repr.nullableMaybe then
                Just (NullableMaybe.choose { userTypes = config.repr.nullableUser } kernelVisibleErased plan.ctorShapes)

            else
                Nothing
    in
    { plan = plan
    , nullable = nullable
    , tagged =
        if config.repr.taggedUnions || config.repr.census /= Nothing then
            Just
                (TaggedUnions.choose kernelVisibleErased
                    (Maybe.map NullableMaybe.chosenInfos nullable |> Maybe.withDefault Mono.layoutMapEmpty)
                    plan.ctorShapes
                )

        else
            Nothing
    , kernelVisible = kernelVisible
    , kernelVisibleErased = kernelVisibleErased
    }


{-| What `conflicts` compares of a type: whether its values are held as the field of the wrapper, the
form of the value or of that field, and the kind of a slot that holds it.
-}
type alias Held =
    { erased : Bool
    , nullable : Maybe Mono.NullableInfo
    , tagged : Maybe (List ( String, Mono.TagForm ))
    , slot : RepresentationMeets.SlotKind
    }


{-| Returns those of `meets` whose two types `choices` hold in different forms. No code is right
for such a value, so each is a fault of the compiler: some step lost a type.

`ctorShapes` must be the constructors of the program before the erasure, as the types of the
meets are. The fields of a custom type are compared too, since their types are not among its
arguments: with `type T a = T (Maybe a)`, a meet of `T String` with `T b` has a `Maybe String`
where the other side expects a `Maybe b`.

-}
conflicts : Mono.LayoutMap (List Mono.CtorShape) -> Choices -> List RepresentationMeets.Meet -> List RepresentationMeets.Meet
conflicts ctorShapes choices meets =
    let
        nullableInfos : Mono.LayoutMap Mono.NullableInfo
        nullableInfos =
            choices.nullable |> Maybe.map NullableMaybe.chosenInfos |> Maybe.withDefault Mono.layoutMapEmpty

        taggedForms : Mono.LayoutMap (List ( String, Mono.TagForm ))
        taggedForms =
            choices.tagged |> Maybe.map TaggedUnions.taggedForms |> Maybe.withDefault Mono.layoutMapEmpty

        heldBy : Mono.MonoType -> Held
        heldBy t =
            let
                inside : Mono.MonoType
                inside =
                    EraseWrappers.eraseType choices.plan.erasable t
            in
            { erased = EraseWrappers.isErasable choices.plan.erasable t
            , nullable = Mono.layoutMapGet inside nullableInfos
            , tagged = Mono.layoutMapGet inside taggedForms
            , slot = RepresentationMeets.slotKindOf inside
            }

        fieldsOf : Mono.MonoType -> List Mono.MonoType
        fieldsOf t =
            Mono.layoutMapGet t ctorShapes |> Maybe.withDefault [] |> List.concatMap .fieldTypes

        -- `seen` has the pairs of custom types whose fields are being compared, for recursive types.
        differ : Set.Set String -> Bool -> Mono.MonoType -> Mono.MonoType -> Bool
        differ seen root a b =
            if Mono.eqKeyLayout a b then
                False

            else
                let
                    ( heldA, heldB ) =
                        ( heldBy a, heldBy b )
                in
                if { heldA | slot = heldB.slot } /= heldB || (not root && heldA.slot /= heldB.slot) then
                    True

                else
                    case ( a, b ) of
                        ( Mono.MCustom _ _ _, Mono.MCustom _ _ _ ) ->
                            let
                                pair : String
                                pair =
                                    Mono.toComparableLayoutType a ++ " | " ++ Mono.toComparableLayoutType b
                            in
                            not (Set.member pair seen) && anyPart (Set.insert pair seen) (fieldsOf a) (fieldsOf b)

                        ( Mono.MList x, Mono.MList y ) ->
                            differ seen False (Hash.value x) (Hash.value y)

                        ( Mono.MTuple xs, Mono.MTuple ys ) ->
                            anyPart seen (List.map Hash.value (Mono.tupleToList xs)) (List.map Hash.value (Mono.tupleToList ys))

                        ( Mono.MRecord xs, Mono.MRecord ys ) ->
                            Dict.toList xs
                                |> List.any
                                    (\( name, x ) ->
                                        case Dict.get name ys of
                                            Just y ->
                                                differ seen False (Hash.value x) (Hash.value y)

                                            Nothing ->
                                                False
                                    )

                        ( Mono.MFunction _ _ _, Mono.MFunction _ _ _ ) ->
                            functionsDiffer seen a b

                        _ ->
                            False

        -- One arrow at a time, since the same function can be recorded with its parameters in one stage or in
        -- several.
        functionsDiffer : Set.Set String -> Mono.MonoType -> Mono.MonoType -> Bool
        functionsDiffer seen a b =
            case ( Mono.afterOneArgument a, Mono.afterOneArgument b ) of
                ( Just ( paramA, restA ), Just ( paramB, restB ) ) ->
                    differ seen False paramA paramB || functionsDiffer seen restA restB

                _ ->
                    differ seen False a b

        anyPart : Set.Set String -> List Mono.MonoType -> List Mono.MonoType -> Bool
        anyPart seen xs ys =
            List.map2 (differ seen False) xs ys |> List.any identity
    in
    List.filter (\m -> differ Set.empty m.root m.a m.b) meets
