module Compiler.MonoOpt.KernelVisible exposing
    ( KvSet, compute, empty
    , isVisible, isVisibleCtor, isVisibleInstance
    , size, ctorList, rootCount
    , mapInstances, sameAs
    , NodeFacts, factsOfNode, withRoots
    , Root, rootKey, rootsOf, ofRoots, ofFacts
    )

{-| Some kernels build custom values, or read the ones they are given, and rely on
how those are laid out. A pass that changes how a custom type is represented must
leave such a type alone. This module works out which types those are in one program.

A _kernel_ is a function or value implemented outside Elm, and a type is
_kernel-visible_ when a kernel is taken to depend on its layout. The compiler cannot
read a kernel, so the answer rests on the tables in `Compiler.IR.Kernel.Visibility`,
and is no better than they are.

`compute` collects _root_ types from the program, and then closes the set over what
the roots contain. How far that goes depends on what is known about the code that
gets the values.

  - _Deny-all_ is for code about which nothing is known. Type arguments, constructor
    fields, list and tuple elements, record fields, and function parameters and
    results are all followed.
  - _Declared_ is for code that is listed with types it handles. Only the listed
    types found in the root are marked, together with what their constructor fields
    hold. A field declared as a bare type variable is not followed, so `Maybe a`
    can be visible without what it holds. Of a function in a field only the
    parameters are followed.

The roots are these.

  - The argument and result types of a kernel call: deny-all for a kernel that
    `Visibility.kernelUse` does not list, declared for one it lists as `Inspects`. A
    `Transparent` kernel gives none. A kernel used as a value is treated by the same
    rule, with its type as the root.
  - The type at each use of a _kernel alias_, a global whose whole definition is a
    reference to a kernel. It is treated as a use of that kernel, because the alias's
    own type can have variables where the use has types.
  - The type of an effect manager's leaf: declared with the types that
    `Visibility.managerUses` lists for the manager, and deny-all if it lists none.
  - The types of ports, of the flags a host gives the program, and of the function
    that makes the flags: deny-all.
  - Each kernel-owned type (`Visibility.kernelOwned`) in the graph's table of
    constructor shapes: declared, with itself as the listed type.

@docs KvSet, compute, empty
@docs isVisible, isVisibleCtor, isVisibleInstance
@docs size, ctorList, rootCount
@docs mapInstances, sameAs
@docs NodeFacts, factsOfNode, withRoots
@docs Root, rootKey, rootsOf, ofRoots, ofFacts

-}

import Array
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Kernel.Visibility as Visibility
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.Monomorphize.Analysis as Analysis
import Compiler.Monomorphize.RepresentationMeets as RepresentationMeets
import Dict
import Hash
import Set exposing (Set)


{-| The custom types of one program that are taken to be kernel-visible. `compute`
makes one from a program, and `empty` holds none.

It answers for a type constructor, such as `Maybe`, and for a custom type at its
type arguments, such as `Maybe Int`. The second answer is finer: a call of
`String.toInt` makes the constructor `Maybe` visible and the type `Maybe Int`, but
not every other `Maybe`. Two types with the same layout key (`Mono.layoutKeyOf`)
count as the same type.

-}
type KvSet
    = KvSet { ctors : Set ( String, String ), instances : Mono.LayoutSet, roots : Int }


{-| The set in which no type is visible.
-}
empty : KvSet
empty =
    KvSet { ctors = Set.empty, instances = Mono.layoutSetEmpty, roots = 0 }


{-| Returns the number of type constructors in the set.
-}
size : KvSet -> Int
size (KvSet kv) =
    Set.size kv.ctors


{-| Returns the set with `f` applied to each custom type at its type arguments. The
type constructors stay as they were, so `isVisible` and `isVisibleCtor` give the
same answers as before.

It carries a set over a rewrite of the program's types without computing it again.
A set computed again on the rewritten program can be larger.

-}
mapInstances : (Mono.MonoType -> Mono.MonoType) -> KvSet -> KvSet
mapInstances f (KvSet kv) =
    KvSet { kv | instances = Mono.layoutMapFoldl (\t () acc -> Mono.layoutSetInsert (f t) acc) Mono.layoutSetEmpty kv.instances }


{-| Returns whether two sets hold the same type constructors and the same custom
types.
-}
sameAs : KvSet -> KvSet -> Bool
sameAs (KvSet a) (KvSet b) =
    let
        within : Mono.LayoutSet -> Mono.LayoutSet -> Bool
        within big small =
            Mono.layoutMapFoldl (\t () ok -> ok && Mono.layoutSetMember t big) True small
    in
    a.ctors == b.ctors && within a.instances b.instances && within b.instances a.instances


{-| Returns the number of roots the set was computed from. A type that several
places of the program make a root is counted once for each.
-}
rootCount : KvSet -> Int
rootCount (KvSet kv) =
    kv.roots


{-| Returns the type constructors in the set, each as its home module, written as
`ModuleName.toComparableCanonical` writes it, and its name.
-}
ctorList : KvSet -> List ( String, String )
ctorList (KvSet kv) =
    Set.toList kv.ctors


{-| Returns whether `t` is a custom type whose type constructor is in the set,
whatever its type arguments are.
-}
isVisible : KvSet -> Mono.MonoType -> Bool
isVisible kv t =
    case t of
        Mono.MCustom home name _ ->
            isVisibleCtor kv home name

        _ ->
            False


{-| Returns whether the type constructor `home`.`name` is in the set.
-}
isVisibleCtor : KvSet -> ModuleName.Canonical -> String -> Bool
isVisibleCtor (KvSet kv) home name =
    Set.member ( ModuleName.toComparableCanonical home, name ) kv.ctors


{-| Returns whether the custom type `t` itself, at its type arguments, is in the
set.
-}
isVisibleInstance : KvSet -> Mono.MonoType -> Bool
isVisibleInstance (KvSet kv) t =
    Mono.layoutSetMember t kv.instances


{-| How a root type is closed.

`DenyAll` marks every custom type that `denyAll` reaches from the root.

`Declared` carries a set of types. Those of them found in the root are marked, with
what `fieldClosure` reaches from each.

-}
type Mode
    = DenyAll
    | Declared (Set Visibility.TypeRef)


{-| The set as built so far: the marked type constructors (`ctors`) and custom types
(`instances`). `seenDeny` and `seenField` hold the types that `denyAll` and
`fieldClosure` have already entered, which is what ends the walk of a recursive type.
-}
type alias Acc =
    { ctors : Set ( String, String )
    , instances : Mono.LayoutSet
    , seenDeny : Mono.LayoutSet
    , seenField : Mono.LayoutSet
    }


{-| Returns the kernel-visible types of `graph`. `typeEnv` supplies the declarations
of the custom types.
-}
compute : TypeEnv.GlobalTypeEnv -> Mono.MonoGraph -> KvSet
compute typeEnv (Mono.MonoGraph g) =
    ofFacts typeEnv
        { ctorShapes = g.ctorShapes, flagsType = g.flagsType, flagsDecoder = g.flagsDecoder }
        (Array.map (Maybe.map factsOfNode) g.nodes)


{-| What the set takes from one node: the roots that its own body and type give
(`roots`), the uses of globals in its body, each with its type there (`uses`), and the
type of the node, with the kernel it is an alias of if it is one (`nodeType`).
-}
type alias NodeFacts =
    { roots : List Root
    , uses : List ( Mono.SpecId, Mono.MonoType )
    , nodeType : ( Mono.MonoType, RepresentationMeets.Via )
    }


{-| A type a kernel can see, and how it is closed.
-}
type alias Root =
    ( Mode, Mono.MonoType )


{-| Returns the facts of a node, which are a function of the node alone.
-}
factsOfNode : Mono.MonoNode -> NodeFacts
factsOfNode node =
    withRoots node (RepresentationMeets.factsOfNode node)


{-| Returns the facts of a node whose facts for the meets are at hand.
-}
withRoots : Mono.MonoNode -> RepresentationMeets.NodeFacts -> NodeFacts
withRoots node facts =
    { roots = nodeRoots node, uses = facts.uses, nodeType = facts.nodeType }


{-| Returns a text that is the same for two roots that mark the same types.
-}
rootKey : Root -> String
rootKey ( mode, t ) =
    (case mode of
        DenyAll ->
            "all"

        Declared refs ->
            Set.toList refs |> List.map (\( home, name ) -> home ++ "." ++ name) |> String.join ","
    )
        ++ " "
        ++ Mono.toComparableLayoutType t


{-| Returns the kernel-visible types of the program whose nodes have the facts
`facts`, by `SpecId`. `program` is the rest of its graph that they depend on.
-}
ofFacts :
    TypeEnv.GlobalTypeEnv
    -> { ctorShapes : Mono.LayoutMap (List Mono.CtorShape), flagsType : Maybe Mono.MonoType, flagsDecoder : Maybe Mono.SpecId }
    -> Array.Array (Maybe NodeFacts)
    -> KvSet
ofFacts typeEnv program facts =
    ofRoots typeEnv program.ctorShapes (rootsOf program facts)


{-| Returns the types that kernels see in the program whose nodes have the facts `facts`, by
`SpecId`: those of the nodes, and those of the flags the program gets.
-}
rootsOf : { a | flagsType : Maybe Mono.MonoType, flagsDecoder : Maybe Mono.SpecId } -> Array.Array (Maybe NodeFacts) -> List Root
rootsOf program facts =
    let
        nodeTypeAt : Mono.SpecId -> Maybe ( Mono.MonoType, RepresentationMeets.Via )
        nodeTypeAt specId =
            Array.get specId facts |> Maybe.andThen identity |> Maybe.map .nodeType

        -- The alias's own node may have type variables where a use of it has types.
        useRoots : ( Mono.SpecId, Mono.MonoType ) -> List Root -> List Root
        useRoots ( specId, t ) acc =
            case nodeTypeAt specId of
                Just ( _, RepresentationMeets.ViaKernelAlias home name ) ->
                    kernelValueRoots home name t acc

                _ ->
                    acc

        -- The type of the flags a host gives the program and that of the flags init, closed deny-all.
        flagsRoots : List Root
        flagsRoots =
            List.filterMap (Maybe.map (Tuple.pair DenyAll))
                [ program.flagsType
                , program.flagsDecoder |> Maybe.andThen nodeTypeAt |> Maybe.map Tuple.first
                ]

    in
    Array.foldl
        (\maybeFacts acc ->
            case maybeFacts of
                Just f ->
                    List.foldl useRoots (f.roots ++ acc) f.uses

                Nothing ->
                    acc
        )
        flagsRoots
        facts


{-| Returns the kernel-visible types of a program from the types that its kernels see, in any
order and however often each is given, and from the constructors of its types.
-}
ofRoots : TypeEnv.GlobalTypeEnv -> Mono.LayoutMap (List Mono.CtorShape) -> List Root -> KvSet
ofRoots typeEnv ctorShapes roots =
    let
        ownedRoots : List Root
        ownedRoots =
            Mono.layoutMapFoldl
                (\key _ acc ->
                    case key of
                        Mono.MCustom home name _ ->
                            if Visibility.isKernelOwned (ModuleName.toComparableCanonical home) name then
                                ( Declared (Set.singleton ( ModuleName.toComparableCanonical home, name )), key ) :: acc

                            else
                                acc

                        _ ->
                            acc
                )
                []
                ctorShapes

        env : Env
        env =
            { typeEnv = typeEnv, ctorShapes = ctorShapes }

        final : Acc
        final =
            List.foldl
                (\( mode, t ) acc ->
                    case mode of
                        DenyAll ->
                            denyAll env t acc

                        Declared refs ->
                            declared env refs t acc
                )
                { ctors = Set.empty, instances = Mono.layoutSetEmpty, seenDeny = Mono.layoutSetEmpty, seenField = Mono.layoutSetEmpty }
                (ownedRoots ++ roots)
    in
    KvSet { ctors = final.ctors, instances = final.instances, roots = List.length ownedRoots + List.length roots }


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


{-| Returns the roots of one node: those of its body, if it has one, the type of a
port, and the type of an effect manager's leaf. Those of its uses of kernel aliases
are left out, since they need the alias's node too (`ofFacts`).
-}
nodeRoots : Mono.MonoNode -> List ( Mode, Mono.MonoType )
nodeRoots node =
    case node of
        Mono.MonoDefine expr _ ->
            exprRoots expr []

        Mono.MonoTailFunc _ expr _ ->
            exprRoots expr []

        Mono.MonoPortIncoming expr t ->
            ( DenyAll, t ) :: exprRoots expr []

        Mono.MonoPortOutgoing expr t ->
            ( DenyAll, t ) :: exprRoots expr []

        Mono.MonoManagerLeaf home t ->
            case Dict.get (ModuleName.toComparableCanonical home) Visibility.managerUses of
                Just refs ->
                    [ ( Declared (Set.fromList refs), t ) ]

                Nothing ->
                    [ ( DenyAll, t ) ]

        Mono.MonoCtor _ _ _ ->
            []

        Mono.MonoEnum _ _ _ _ ->
            []

        Mono.MonoExtern _ ->
            []


{-| Returns `acc` with the roots added that the kernel uses in `expr` give: calls of a
kernel, and kernels used as values.
-}
exprRoots : Mono.MonoExpr -> List ( Mode, Mono.MonoType ) -> List ( Mode, Mono.MonoType )
exprRoots expr acc =
    case expr of
        Mono.MonoCall _ (Mono.MonoVarKernel _ _ home name _) args resultType _ ->
            let
                types =
                    resultType :: List.map Mono.typeOf args

                acc1 =
                    case Dict.get ( home, name ) Visibility.kernelUse of
                        Just Visibility.Transparent ->
                            acc

                        Just (Visibility.Inspects refs) ->
                            List.map (\t -> ( Declared (Set.fromList refs), t )) types ++ acc

                        Nothing ->
                            List.map (\t -> ( DenyAll, t )) types ++ acc
            in
            List.foldl exprRoots acc1 args

        Mono.MonoVarKernel _ _ home name t ->
            kernelValueRoots home name t acc

        _ ->
            List.foldl exprRoots acc (Traverse.childrenOf expr)


{-| Returns `acc` with the root added for the kernel `home.name` used as a value of
type `t`. A `Transparent` kernel adds none.
-}
kernelValueRoots : String -> String -> Mono.MonoType -> List ( Mode, Mono.MonoType ) -> List ( Mode, Mono.MonoType )
kernelValueRoots home name t acc =
    case Dict.get ( home, name ) Visibility.kernelUse of
        Just Visibility.Transparent ->
            acc

        Just (Visibility.Inspects refs) ->
            ( Declared (Set.fromList refs), t ) :: acc

        Nothing ->
            ( DenyAll, t ) :: acc


{-| Marks the custom type `t`, whose type constructor is `home`.`name`, without looking
inside it.
-}
addCtor : ModuleName.Canonical -> String -> Mono.MonoType -> Acc -> Acc
addCtor home name t acc =
    { acc
        | ctors = Set.insert ( ModuleName.toComparableCanonical home, name ) acc.ctors
        , instances = Mono.layoutSetInsert t acc.instances
    }


{-| Marks the custom types in `t` and in the constructor fields of each one marked. It
follows type arguments, list elements, tuples, record fields, and the parameters and
results of functions.
-}
denyAll : Env -> Mono.MonoType -> Acc -> Acc
denyAll env t acc =
    case t of
        Mono.MCustom home name args ->
            if Mono.layoutSetMember t acc.seenDeny then
                acc

            else
                let
                    acc1 =
                        addCtor home name t { acc | seenDeny = Mono.layoutSetInsert t acc.seenDeny }

                    acc2 =
                        List.foldl (\child a -> denyAll env (Hash.value child) a) acc1 args
                in
                case shapesOf env t of
                    Just shapes ->
                        List.foldl (\s a -> List.foldl (denyAll env) a s.fieldTypes) acc2 shapes

                    Nothing ->
                        acc2

        Mono.MList e ->
            denyAll env (Hash.value e) acc

        Mono.MTuple shape ->
            List.foldl (\child a -> denyAll env (Hash.value child) a) acc (Mono.tupleToList shape)

        Mono.MRecord fields ->
            Dict.foldl (\_ ft a -> denyAll env (Hash.value ft) a) acc fields

        Mono.MFunction _ params result ->
            List.foldl (\child a -> denyAll env (Hash.value child) a) (denyAll env (Hash.value result) acc) params

        _ ->
            acc


{-| Marks the types of `refs` that `t` mentions, each with what `fieldClosure` reaches
from it. Type arguments and function parameters and results are searched, but not the
constructor fields of a type that is not in `refs`.
-}
declared : Env -> Set Visibility.TypeRef -> Mono.MonoType -> Acc -> Acc
declared env refs t acc =
    case t of
        Mono.MCustom home name args ->
            let
                acc1 =
                    if Set.member ( ModuleName.toComparableCanonical home, name ) refs then
                        fieldClosure env t acc

                    else
                        acc
            in
            List.foldl (\child a -> declared env refs (Hash.value child) a) acc1 args

        Mono.MList e ->
            declared env refs (Hash.value e) acc

        Mono.MTuple shape ->
            List.foldl (\child a -> declared env refs (Hash.value child) a) acc (Mono.tupleToList shape)

        Mono.MRecord fields ->
            Dict.foldl (\_ ft a -> declared env refs (Hash.value ft) a) acc fields

        Mono.MFunction _ params result ->
            List.foldl (\child a -> declared env refs (Hash.value child) a) (declared env refs (Hash.value result) acc) params

        _ ->
            acc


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
