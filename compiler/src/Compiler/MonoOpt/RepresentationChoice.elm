module Compiler.MonoOpt.RepresentationChoice exposing
    ( Facts, factsOfNode
    , Program, Inputs, inputsOf, distinct
    , Choices, choose, kernelVisibleAfter, differences
    )

{-| Decides how the custom types of a program are represented: which are erased,
which are nullable and which are tagged unions (`Compiler.MonoOpt.EraseWrappers`,
`Compiler.MonoOpt.NullableMaybe`, `Compiler.MonoOpt.TaggedUnions`).

The decisions are about the program as a whole, but they need only a little of each
node, its _facts_, and of the facts only what they come to together, the _inputs_: which
types the kernels see, and which types one value is viewed at. `choose` gets the inputs and
no node. It does not matter in what order they are or how many nodes give the same one, so
they can be kept from an earlier build and brought up to date for the nodes that changed.
`Compiler.MonoOpt.Representation` applies the decisions to the nodes.

@docs Facts, factsOfNode

@docs Program, Inputs, inputsOf, distinct

@docs Choices, choose, kernelVisibleAfter, differences

-}

import Array exposing (Array)
import Compiler.Config as Config
import Compiler.IR.Mono as Mono
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.MonoOpt.EraseWrappers as EraseWrappers
import Compiler.MonoOpt.KernelVisible as KernelVisible
import Compiler.MonoOpt.NullableMaybe as NullableMaybe
import Compiler.MonoOpt.TaggedUnions as TaggedUnions
import Compiler.Monomorphize.RepresentationMeets as RepresentationMeets
import Set


{-| What the decisions read of one node: what its meets and the kernel-visible types
take from it, and the constructor it is, if it is one.
-}
type alias Facts =
    { meets : RepresentationMeets.NodeFacts
    , kernel : KernelVisible.NodeFacts
    , ctor : Maybe EraseWrappers.CtorSpec
    }


{-| Returns the facts of a node, which are a function of the node alone.
-}
factsOfNode : Mono.MonoNode -> Facts
factsOfNode node =
    let
        meets : RepresentationMeets.NodeFacts
        meets =
            RepresentationMeets.factsOfNode node
    in
    { meets = meets
    , kernel = KernelVisible.withRoots node meets
    , ctor = EraseWrappers.ctorSpecOf node
    }


{-| What the decisions read of a graph besides its nodes.
-}
type alias Program =
    { ctorShapes : Mono.LayoutMap (List Mono.CtorShape)
    , flagsType : Maybe Mono.MonoType
    , flagsDecoder : Maybe Mono.SpecId
    }


{-| What the decisions are made from besides the constructors: the types that kernels see
and the meets.
-}
type alias Inputs =
    { roots : List KernelVisible.Root
    , meets : List RepresentationMeets.Meet
    }


{-| Returns the inputs of the program whose nodes have the facts `facts`, by `SpecId`.
-}
inputsOf : Program -> Array (Maybe Facts) -> Inputs
inputsOf program facts =
    { roots = KernelVisible.rootsOf program (Array.map (Maybe.map .kernel) facts)
    , meets = RepresentationMeets.ofFacts False (Array.map (Maybe.map .meets) facts)
    }


{-| Returns the inputs with one of each, in the reverse of the order they are first met in.
Where two meets differ only in the node or the place they are from, the first is kept.
-}
distinct : Inputs -> Inputs
distinct inputs =
    let
        meetKey : RepresentationMeets.Meet -> String
        meetKey m =
            String.join " | "
                [ Mono.toComparableLayoutType m.a
                , Mono.toComparableLayoutType m.b
                , if m.root then
                    "root"

                  else
                    "interior"
                , case m.via of
                    RepresentationMeets.ViaKernelAlias home name ->
                        home ++ "." ++ name

                    RepresentationMeets.ViaOther ->
                        ""
                ]

        once : (a -> String) -> List a -> List a
        once keyOf items =
            List.foldl
                (\item ( kept, seen ) ->
                    let
                        key : String
                        key =
                            keyOf item
                    in
                    if Set.member key seen then
                        ( kept, seen )

                    else
                        ( item :: kept, Set.insert key seen )
                )
                ( [], Set.empty )
                items
                |> Tuple.first
    in
    { roots = once KernelVisible.rootKey inputs.roots
    , meets = once meetKey inputs.meets
    }


{-| The decisions, with what they were made from.

  - `plan` is the erasure, which erases nothing with `repr.eraseWrappers` off.
  - `nullable` are the nullable types, if `repr.nullableMaybe` is on.
  - `tagged` are the tagged unions, if `repr.taggedUnions` or `repr.census` is on.
  - `kernelVisible` and `meets` are those of the program as it is.
  - `kernelVisibleErased` and `meetsErased` are the same two carried over the
    erasure, from which the nullable types were chosen. The tagged unions were chosen
    from the meets, and from `kernelVisibleFinal`.
  - `kernelVisibleFinal` is closed again from the erased roots. A carried set can miss
    a type that the erasure exposes: a wrapper of a type variable, whose field the
    closure does not follow, erased to a type whose fields it does.

-}
type alias Choices =
    { plan : EraseWrappers.Plan
    , nullable : Maybe NullableMaybe.Choice
    , tagged : Maybe TaggedUnions.TagChoice
    , kernelVisible : KernelVisible.KvSet
    , kernelVisibleErased : KernelVisible.KvSet
    , kernelVisibleFinal : KernelVisible.KvSet
    , meets : List RepresentationMeets.Meet
    , meetsErased : List RepresentationMeets.Meet
    }


{-| Makes the decisions that `config` asks for about a program with these inputs. `ctors` has,
by `SpecId`, the constructors that are nodes. They decide nothing: the plan keeps those of the
erased types.
-}
choose : Config.EcoConfig -> TypeEnv.GlobalTypeEnv -> Program -> Inputs -> Array (Maybe EraseWrappers.CtorSpec) -> Choices
choose config typeEnv program inputs ctors =
    let
        kernelVisible : KernelVisible.KvSet
        kernelVisible =
            KernelVisible.ofRoots typeEnv program.ctorShapes inputs.roots

        meets : List RepresentationMeets.Meet
        meets =
            inputs.meets

        plan : EraseWrappers.Plan
        plan =
            if config.repr.eraseWrappers then
                EraseWrappers.planFrom
                    { allowUnboxed = config.repr.eraseUnboxed
                    , meetsOk =
                        if config.repr.eraseUnboxed then
                            EraseWrappers.consistentWith meets

                        else
                            identity
                    , meets = meets
                    }
                    kernelVisible
                    program.ctorShapes
                    ctors

            else
                EraseWrappers.planNothing program.ctorShapes

        erasing : Bool
        erasing =
            not (EraseWrappers.erasableIsEmpty plan.erasable)

        ( kernelVisibleErased, meetsErased ) =
            if erasing then
                ( EraseWrappers.translateKv plan.erasable kernelVisible
                , RepresentationMeets.translate (EraseWrappers.eraseType plan.erasable) meets
                )

            else
                ( kernelVisible, meets )

        nullable : Maybe NullableMaybe.Choice
        nullable =
            if config.repr.nullableMaybe then
                Just (NullableMaybe.choose { userTypes = config.repr.nullableUser } kernelVisibleErased meetsErased plan.ctorShapes)

            else
                Nothing

        tagNeeded : Bool
        tagNeeded =
            config.repr.taggedUnions || config.repr.census /= Nothing

        kernelVisibleFinal : KernelVisible.KvSet
        kernelVisibleFinal =
            if erasing && tagNeeded then
                kernelVisibleAfter typeEnv inputs plan

            else
                kernelVisibleErased
    in
    { plan = plan
    , nullable = nullable
    , tagged =
        if tagNeeded then
            Just
                (TaggedUnions.choose kernelVisibleFinal
                    meetsErased
                    (Maybe.map NullableMaybe.chosenInfos nullable |> Maybe.withDefault Mono.layoutMapEmpty)
                    plan.ctorShapes
                )

        else
            Nothing
    , kernelVisible = kernelVisible
    , kernelVisibleErased = kernelVisibleErased
    , kernelVisibleFinal = kernelVisibleFinal
    , meets = meets
    , meetsErased = meetsErased
    }


{-| Returns the kernel-visible types of the program once the erasure `plan` is
applied, closed from the roots of the program with their types erased.
-}
kernelVisibleAfter : TypeEnv.GlobalTypeEnv -> Inputs -> EraseWrappers.Plan -> KernelVisible.KvSet
kernelVisibleAfter typeEnv inputs plan =
    KernelVisible.ofRoots typeEnv
        plan.ctorShapes
        (List.map (Tuple.mapSecond (EraseWrappers.eraseType plan.erasable)) inputs.roots)


{-| Returns what differs between the decisions of two runs, for a few types: which are erased and
to what, which are nullable, which are tagged unions and how, and which the kernels see.
-}
differences : Choices -> Choices -> List String
differences one other =
    let
        compare : String -> (a -> a -> Bool) -> Mono.LayoutMap a -> Mono.LayoutMap a -> List String
        compare what same first second =
            let
                missing : Mono.LayoutMap a -> Mono.LayoutMap a -> List String
                missing from to =
                    Mono.layoutMapFoldl
                        (\t v acc ->
                            case Mono.layoutMapGet t to of
                                Just w ->
                                    if same v w then
                                        acc

                                    else
                                        (what ++ " " ++ Mono.toComparableLayoutType t) :: acc

                                Nothing ->
                                    (what ++ " " ++ Mono.toComparableLayoutType t) :: acc
                        )
                        []
                        from
            in
            List.take 5 (missing first second ++ missing second first)

        nullable : Choices -> Mono.LayoutMap Mono.NullableInfo
        nullable choices =
            Maybe.withDefault Mono.layoutMapEmpty (Maybe.map NullableMaybe.chosenInfos choices.nullable)

        sameTag : Result x a -> Result x a -> Bool
        sameTag a b =
            case ( a, b ) of
                ( Err _, Err _ ) ->
                    True

                _ ->
                    a == b
    in
    compare "erased" (\( _, a ) ( _, b ) -> Mono.eqLayout a b) one.plan.erasable.types other.plan.erasable.types
        ++ compare "nullable" (==) (nullable one) (nullable other)
        ++ compare "tagged" sameTag (Maybe.withDefault Mono.layoutMapEmpty one.tagged) (Maybe.withDefault Mono.layoutMapEmpty other.tagged)
        ++ (if KernelVisible.sameAs one.kernelVisibleFinal other.kernelVisibleFinal then
                []

            else
                [ "the kernel-visible types" ]
           )
