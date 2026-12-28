module Compiler.Monomorphize.RepresentationMeets exposing
    ( Meet, Via(..), collect, collectWithMoveOnly, translate, Components, components, componentOf
    , SlotKind(..), slotKindOf
    , movesOnly
    , validate
    , NodeFacts, factsOfNode, ofFacts
    )

{-| A pass that changes how the values of a type are represented has to know under
which other types such a value is seen, or one place could build a value in a way
that another does not expect. This module finds where one runtime value has two
types.

The monomorphized graph records a type at each expression, and two types
recorded for one value can differ: an argument's and its parameter's, or a
variable's at its binding and at a use. Such a place is a _meet_. For example, one
type can have a type variable where the other has a concrete type. Types that differ
only in lambda sets, or in the ids of boxed type variables, are not a meet, since
values are laid out alike under both.

A meet is at the _root_ when the two types are of the whole value, and
_interior_ when they are of a part of it, under a constructor, list, tuple,
record or function arrow. The difference matters where one type is raw (`Int`,
`Float`, `Char`) and the other boxed. A whole value can be boxed or unboxed on
its way from one place to the other, but not a part of an object that is already
built.

`collect` finds the meets of a graph, `components` groups the types that they
connect, and `validate` checks the meets of a finished graph.

The arguments and result of a direct kernel call are left out.
`Compiler.MonoOpt.KernelVisible` finds the types that kernels build or read.

@docs Meet, Via, collect, collectWithMoveOnly, translate, Components, components, componentOf
@docs SlotKind, slotKindOf
@docs movesOnly
@docs validate
@docs NodeFacts, factsOfNode, ofFacts

-}

import Array
import Compiler.IR.Kernel.Visibility as Visibility
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as Traverse
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Hash
import Set exposing (Set)


{-| Two different types recorded for one value, or for one part of a value.

`root` is `True` for the whole value and `False` for a part of it. `spec` is the
SpecId of the node the meet was found in, and `site` names the kind of place, for
messages.

-}
type alias Meet =
    { a : Mono.MonoType
    , b : Mono.MonoType
    , root : Bool
    , spec : Int
    , site : String
    , via : Via
    }


{-| Where the second type of a meet, `b`, comes from.

`ViaKernelAlias home name` marks a meet between a use of a global, on the side of
`a`, and the global's own node, on the side of `b`, when that node is a definition
whose whole body is a reference to the kernel `home.name`.

`ViaOther` marks any other meet.

-}
type Via
    = ViaKernelAlias String String
    | ViaOther


{-| Tells whether the meet `m` only moves a value through a kernel, so that it
does not limit how the value is represented.

That is so when the meet is between a use of a kernel alias (`ViaKernelAlias`)
and the alias's node, and the node has a type variable there. The kernel must
also be listed in `Compiler.IR.Kernel.Visibility.kernelUse`, which says what a
kernel does with custom values. A kernel that is not listed is taken to look inside
the values it is given, and the `Debug` kernels are left out although they are
listed.

-}
movesOnly : Meet -> Bool
movesOnly m =
    case ( m.via, m.b ) of
        ( ViaKernelAlias home name, Mono.MVar _ _ ) ->
            home /= "Debug" && Dict.member ( home, name ) Visibility.kernelUse

        _ ->
            False


{-| How a value is held in a slot of a heap object: raw, as an `Int` (`KInt`), a
`Float` (`KFloat`) or a `Char` (`KChar`), or boxed (`KBoxed`).
-}
type SlotKind
    = KInt
    | KFloat
    | KChar
    | KBoxed


{-| Returns the slot kind of a type. Only `Int`, `Float` and `Char` are raw; a
type variable is boxed, whatever its constraint.
-}
slotKindOf : Mono.MonoType -> SlotKind
slotKindOf t =
    case t of
        Mono.MInt ->
            KInt

        Mono.MFloat ->
            KFloat

        Mono.MChar ->
            KChar

        _ ->
            KBoxed



-- ====== COLLECTION ======


{-| The types of the local variables in scope, by name.
-}
type alias Env =
    Dict String Mono.MonoType


{-| Returns the meets of `graph` that the module docstring describes, each with the
meets of its parts, except those that only move a value (`movesOnly`).
-}
collect : Mono.MonoGraph -> List Meet
collect graph =
    collectWith False graph


{-| Returns what `collect` does, together with the meets that only move a value.
-}
collectWithMoveOnly : Mono.MonoGraph -> List Meet
collectWithMoveOnly graph =
    collectWith True graph


{-| Returns the meets of a graph, with those that `movesOnly` holds for when
`keepMoveOnly` is `True`.
-}
collectWith : Bool -> Mono.MonoGraph -> List Meet
collectWith keepMoveOnly (Mono.MonoGraph g) =
    ofFacts keepMoveOnly (Array.map (Maybe.map factsOfNode) g.nodes)


{-| What the meets of a program take from one node.

  - `nodeType` is the node's type as a use of it sees it, and the origin of a meet
    with it.
  - `uses` are the uses of globals in its body, each with the type it has there.
  - `meets` are its meets, those between a use of a global and the global's node
    left out: they need the other node's `nodeType` too. Their `spec` is not set.

-}
type alias NodeFacts =
    { nodeType : ( Mono.MonoType, Via )
    , uses : List ( Mono.SpecId, Mono.MonoType )
    , meets : List Meet
    }


{-| Returns the facts of a node, which are a function of the node alone.
-}
factsOfNode : Mono.MonoNode -> NodeFacts
factsOfNode node =
    { nodeType = nodeTypeOf node
    , uses = usesOf node
    , meets = nodeMeets node []
    }


{-| Returns the meets of the program whose nodes have the facts `facts`, by
`SpecId`, with those that `movesOnly` holds for when `keepMoveOnly` is `True`.
-}
ofFacts : Bool -> Array.Array (Maybe NodeFacts) -> List Meet
ofFacts keepMoveOnly facts =
    let
        keep : Int -> Meet -> List Meet -> List Meet
        keep i m acc =
            if keepMoveOnly || not (movesOnly m) then
                { m | spec = i } :: acc

            else
                acc

        useMeets : Int -> ( Mono.SpecId, Mono.MonoType ) -> List Meet -> List Meet
        useMeets i ( specId, t ) acc =
            case Array.get specId facts |> Maybe.andThen identity of
                Just callee ->
                    let
                        ( nt, via ) =
                            callee.nodeType
                    in
                    if Mono.eqKeyLayout t nt then
                        acc

                    else
                        List.foldl (\m -> keep i { m | via = via }) acc (splitAt ("global->" ++ String.fromInt specId) t nt True [])

                Nothing ->
                    acc
    in
    Array.foldl
        (\maybeFacts ( acc, i ) ->
            case maybeFacts of
                Just f ->
                    ( List.foldl (useMeets i) (List.foldl (keep i) acc f.meets) f.uses, i + 1 )

                Nothing ->
                    ( acc, i + 1 )
        )
        ( [], 0 )
        facts
        |> Tuple.first


{-| Returns the type that a use of a node is compared with, and the origin of a
meet with it.
-}
nodeTypeOf : Mono.MonoNode -> ( Mono.MonoType, Via )
nodeTypeOf node =
    case node of
        Mono.MonoCtor _ shape t ->
            if List.isEmpty shape.fieldTypes then
                ( t, ViaOther )

            else
                ( Mono.mFunction Mono.topSynth shape.fieldTypes t, ViaOther )

        Mono.MonoEnum _ _ _ t ->
            ( t, ViaOther )

        Mono.MonoDefine (Mono.MonoVarKernel _ _ home name _) _ ->
            ( Mono.nodeType node, ViaKernelAlias home name )

        _ ->
            ( Mono.nodeType node, ViaOther )


{-| Returns the uses of globals in a node's body, each with its type there.
-}
usesOf : Mono.MonoNode -> List ( Mono.SpecId, Mono.MonoType )
usesOf node =
    let
        uses : Mono.MonoExpr -> List ( Mono.SpecId, Mono.MonoType )
        uses =
            Traverse.foldExpr
                (\expr acc ->
                    case expr of
                        Mono.MonoVarGlobal _ specId t ->
                            ( specId, t ) :: acc

                        _ ->
                            acc
                )
                []
    in
    case node of
        Mono.MonoDefine expr _ ->
            uses expr

        Mono.MonoTailFunc _ expr _ ->
            uses expr

        Mono.MonoPortIncoming expr _ ->
            uses expr

        Mono.MonoPortOutgoing expr _ ->
            uses expr

        _ ->
            []


{-| Adds to `acc` the meets of one node, without those of its uses of globals. The
expression of a `MonoDefine`, and the parameters and body of a `MonoTailFunc`, are also
compared with the node's type; the expression of a port is not.
-}
nodeMeets : Mono.MonoNode -> List Meet -> List Meet
nodeMeets node acc =
    case node of
        Mono.MonoDefine expr t ->
            splitAt "define" (Mono.typeOf expr) t True (exprMeets Dict.empty expr acc)

        Mono.MonoTailFunc params expr t ->
            splitAt "tailFunc" (tailFuncType params expr) t True (exprMeets (Dict.fromList params) expr acc)

        Mono.MonoPortIncoming expr _ ->
            exprMeets Dict.empty expr acc

        Mono.MonoPortOutgoing expr _ ->
            exprMeets Dict.empty expr acc

        _ ->
            acc


{-| Returns the type of a tail-recursive function from its parameters and body.
-}
tailFuncType : List ( String, Mono.MonoType ) -> Mono.MonoExpr -> Mono.MonoType
tailFuncType params body =
    Mono.mFunction Mono.topSynth (List.map Tuple.second params) (Mono.typeOf body)


{-| Returns `meets` with both types of each rewritten by `f` and compared again:
a pair that `f` makes alike is dropped, and parts that newly differ are added. A
meet that only moves a value (`movesOnly`) after the rewrite is dropped too.

It serves a pass that rewrites the types of a graph, in place of collecting
again. The two can differ, since the meets of an expression that the pass
removed stay here.

-}
translate : (Mono.MonoType -> Mono.MonoType) -> List Meet -> List Meet
translate f meets =
    List.foldl
        (\m acc ->
            List.filterMap
                (\m1 ->
                    let
                        m2 =
                            { m1 | spec = m.spec, via = m.via }
                    in
                    if movesOnly m2 then
                        Nothing

                    else
                        Just m2
                )
                (splitAt m.site (f m.a) (f m.b) m.root [])
                ++ acc
        )
        []
        meets


{-| Does what `splitAt` does, with an empty site.
-}
split : Mono.MonoType -> Mono.MonoType -> Bool -> List Meet -> List Meet
split a b root acc =
    splitAt "" a b root acc


{-| Adds to `acc` the meet of `a` and `b`, and those of their corresponding parts,
unless the two lay a value out alike (`Mono.eqKeyLayout`).

Parts are compared where both types are lists, tuples, records, the same custom
type, or functions with as many parameters in their first stage. A part's meet
has `root` `False`. A meet made here has -1 as its `spec` and `ViaOther` as its
`via`, for the caller to replace.

-}
splitAt : String -> Mono.MonoType -> Mono.MonoType -> Bool -> List Meet -> List Meet
splitAt site a b root acc =
    if Mono.eqKeyLayout a b then
        acc

    else
        case ( a, b ) of
            ( Mono.MVar _ _, _ ) ->
                { a = a, b = b, root = root, spec = -1, site = site, via = ViaOther } :: acc

            ( _, Mono.MVar _ _ ) ->
                { a = a, b = b, root = root, spec = -1, site = site, via = ViaOther } :: acc

            ( Mono.MList x, Mono.MList y ) ->
                splitAt site (Hash.value x) (Hash.value y) False ({ a = a, b = b, root = root, spec = -1, site = site, via = ViaOther } :: acc)

            ( Mono.MTuple xs, Mono.MTuple ys ) ->
                List.foldl (\( x, y ) ac -> splitAt site (Hash.value x) (Hash.value y) False ac)
                    ({ a = a, b = b, root = root, spec = -1, site = site, via = ViaOther } :: acc)
                    (List.map2 Tuple.pair (Mono.tupleToList xs) (Mono.tupleToList ys))

            ( Mono.MRecord xs, Mono.MRecord ys ) ->
                Dict.foldl
                    (\name x ac ->
                        case Dict.get name ys of
                            Just y ->
                                splitAt site (Hash.value x) (Hash.value y) False ac

                            Nothing ->
                                ac
                    )
                    ({ a = a, b = b, root = root, spec = -1, site = site, via = ViaOther } :: acc)
                    xs

            ( Mono.MCustom h1 n1 xs, Mono.MCustom h2 n2 ys ) ->
                if h1 == h2 && n1 == n2 then
                    List.foldl (\( x, y ) ac -> splitAt site (Hash.value x) (Hash.value y) False ac)
                        ({ a = a, b = b, root = root, spec = -1, site = site, via = ViaOther } :: acc)
                        (List.map2 Tuple.pair xs ys)

                else
                    { a = a, b = b, root = root, spec = -1, site = site, via = ViaOther } :: acc

            ( Mono.MFunction _ ps r, Mono.MFunction _ qs s ) ->
                if List.length ps == List.length qs then
                    List.foldl (\( x, y ) ac -> splitAt site (Hash.value x) (Hash.value y) False ac)
                        (splitAt site (Hash.value r) (Hash.value s) False ({ a = a, b = b, root = root, spec = -1, site = site, via = ViaOther } :: acc))
                        (List.map2 Tuple.pair ps qs)

                else
                    { a = a, b = b, root = root, spec = -1, site = site, via = ViaOther } :: acc

            _ ->
                { a = a, b = b, root = root, spec = -1, site = site, via = ViaOther } :: acc


{-| Returns the type left after applying a function of type `t` to `n` arguments,
or `Nothing` when `n` does not end at a stage boundary or is more than `t` takes.
-}
applied : Int -> Mono.MonoType -> Maybe Mono.MonoType
applied n t =
    if n == 0 then
        Just t

    else
        case t of
            Mono.MFunction _ params result ->
                let
                    k =
                        List.length params
                in
                if n >= k then
                    applied (n - k) (Hash.value result)

                else
                    Nothing

            _ ->
                Nothing


{-| Adds to `acc` the meets in `expr` and the expressions inside it. `env` holds the
types of the local variables in scope; a use of a variable that is not in it adds
no meet, and neither does a use of a global (`ofFacts` adds those).
-}
exprMeets : Env -> Mono.MonoExpr -> List Meet -> List Meet
exprMeets env expr acc =
    let
        recur e a =
            exprMeets env e a

        children a =
            List.foldl recur a (Traverse.childrenOf expr)
    in
    case expr of
        Mono.MonoVarLocal name t ->
            case Dict.get name env of
                Just bound ->
                    splitAt "local" bound t True acc

                Nothing ->
                    acc

        Mono.MonoCall _ (Mono.MonoVarKernel _ _ _ _ _) _ _ _ ->
            -- Left out on purpose: see the module docstring.
            children acc

        Mono.MonoCall _ func args t _ ->
            let
                ft =
                    Mono.typeOf func

                ( params, _ ) =
                    Mono.decomposeFunctionType ft

                acc1 =
                    List.foldl (\( arg, p ) ac -> splitAt "callArg" (Mono.typeOf arg) p True ac)
                        acc
                        (List.map2 Tuple.pair args params)

                acc2 =
                    case applied (List.length args) ft of
                        Just r ->
                            splitAt "callResult" r t True acc1

                        Nothing ->
                            acc1
            in
            children acc2

        Mono.MonoClosure info body _ ->
            let
                env1 =
                    List.foldl (\( n, e, _ ) d -> Dict.insert n (Mono.typeOf e) d)
                        (List.foldl (\( n, t ) d -> Dict.insert n t d) env info.params)
                        info.captures

                acc1 =
                    List.foldl (\( _, e, _ ) ac -> recur e ac) acc info.captures
            in
            exprMeets env1 body acc1

        Mono.MonoLet def body t ->
            let
                ( env1, acc1 ) =
                    case def of
                        Mono.MonoDef name e ->
                            ( Dict.insert name (Mono.typeOf e) env, exprMeets (Dict.insert name (Mono.typeOf e) env) e acc )

                        Mono.MonoTailDef name params e ->
                            let
                                withName =
                                    Dict.insert name (tailFuncType params e) env
                            in
                            ( withName, exprMeets (List.foldl (\( n, pt ) d -> Dict.insert n pt d) withName params) e acc )
            in
            splitAt "letBody" (Mono.typeOf body) t True (exprMeets env1 body acc1)

        Mono.MonoDestruct (Mono.MonoDestructor name path ty) inner t ->
            let
                env1 =
                    Dict.insert name ty env

                acc1 =
                    pathRootMeet env path (splitAt "destructPath" (Mono.getMonoPathType path) ty True acc)
            in
            splitAt "destructBody" (Mono.typeOf inner) t True (exprMeets env1 inner acc1)

        Mono.MonoCase _ _ decider jumps t ->
            let
                acc1 =
                    deciderRootMeets env decider acc

                branchTypes =
                    List.map (Mono.typeOf << Tuple.second) jumps ++ inlineLeafTypes decider []

                acc2 =
                    List.foldl (\bt ac -> splitAt "caseBranch" bt t True ac) acc1 branchTypes

            in
            children acc2

        Mono.MonoIf branches final t ->
            let
                acc1 =
                    List.foldl (\( _, e ) ac -> splitAt "if" (Mono.typeOf e) t True ac) (split (Mono.typeOf final) t True acc) branches
            in
            children acc1

        Mono.MonoList _ items t ->
            case t of
                Mono.MList elem ->
                    children (List.foldl (\i ac -> splitAt "list" (Mono.typeOf i) (Hash.value elem) True ac) acc items)

                _ ->
                    children acc

        Mono.MonoTupleCreate _ elems t ->
            case t of
                Mono.MTuple slots ->
                    children (List.foldl (\( e, s ) ac -> splitAt "tuple" (Mono.typeOf e) (Hash.value s) True ac) acc (List.map2 Tuple.pair (Mono.tupleToList elems) (Mono.tupleToList slots)))

                _ ->
                    children acc

        Mono.MonoRecordCreate fields t ->
            case t of
                Mono.MRecord fts ->
                    children
                        (List.foldl
                            (\( n, e ) ac ->
                                case Dict.get n fts of
                                    Just ft ->
                                        splitAt "record" (Mono.typeOf e) (Hash.value ft) True ac

                                    Nothing ->
                                        ac
                            )
                            acc
                            fields
                        )

                _ ->
                    children acc

        Mono.MonoTailCall _ args _ ->
            -- A tail call names each argument after the parameter it becomes.
            children
                (List.foldl
                    (\( name, e ) ac ->
                        case Dict.get name env of
                            Just param ->
                                splitAt "tailArg" (Mono.typeOf e) param True ac

                            Nothing ->
                                ac
                    )
                    acc
                    args
                )

        Mono.MonoRecordUpdate record updates t ->
            case t of
                Mono.MRecord fts ->
                    children
                        (List.foldl
                            (\( name, e ) ac ->
                                case Dict.get name fts of
                                    Just ft ->
                                        splitAt "update" (Mono.typeOf e) (Hash.value ft) True ac

                                    Nothing ->
                                        ac
                            )
                            (splitAt "updated" (Mono.typeOf record) t True acc)
                            updates
                        )

                _ ->
                    children acc

        Mono.MonoRecordAccess inner name t ->
            case Mono.typeOf inner of
                Mono.MRecord fts ->
                    case Dict.get name fts of
                        Just ft ->
                            children (splitAt "access" (Hash.value ft) t True acc)

                        Nothing ->
                            children acc

                _ ->
                    children acc

        _ ->
            children acc


{-| Adds to `acc` the meet between the type a destructuring path gives the variable
it starts from and that variable's type in `env`.
-}
pathRootMeet : Env -> Mono.MonoPath -> List Meet -> List Meet
pathRootMeet env path acc =
    case path of
        Mono.MonoRoot name t ->
            case Dict.get name env of
                Just bound ->
                    splitAt "pathRoot" bound t True acc

                Nothing ->
                    acc

        Mono.MonoIndex _ _ _ inner ->
            pathRootMeet env inner acc

        Mono.MonoField _ _ inner ->
            pathRootMeet env inner acc

        Mono.MonoUnbox _ inner ->
            pathRootMeet env inner acc


{-| Does what `pathRootMeet` does, for a path in a decision tree.
-}
dtRootMeet : Env -> Mono.MonoDtPath -> List Meet -> List Meet
dtRootMeet env path acc =
    case path of
        Mono.DtRoot name t ->
            case Dict.get name env of
                Just bound ->
                    splitAt "dtRoot" bound t True acc

                Nothing ->
                    acc

        Mono.DtIndex _ _ _ inner ->
            dtRootMeet env inner acc

        Mono.DtUnbox _ inner ->
            dtRootMeet env inner acc


{-| Adds to `acc` the meets of `dtRootMeet` for each path tested in a decision tree.
-}
deciderRootMeets : Env -> Mono.Decider a -> List Meet -> List Meet
deciderRootMeets env decider acc =
    case decider of
        Mono.Leaf _ ->
            acc

        Mono.Chain tests success failure ->
            NE.foldr (\( p, _ ) ac -> dtRootMeet env p ac) acc tests
                |> deciderRootMeets env success
                |> deciderRootMeets env failure

        Mono.FanOut path edges fallback ->
            NE.foldr (\( _, d ) ac -> deciderRootMeets env d ac) (dtRootMeet env path acc) edges
                |> deciderRootMeets env fallback


{-| Adds to `acc` the types of the branches held in the leaves of a decision tree. A
leaf that jumps to a branch adds nothing.
-}
inlineLeafTypes : Mono.Decider Mono.MonoChoice -> List Mono.MonoType -> List Mono.MonoType
inlineLeafTypes decider acc =
    case decider of
        Mono.Leaf (Mono.Inline e) ->
            Mono.typeOf e :: acc

        Mono.Leaf (Mono.Jump _) ->
            acc

        Mono.Chain _ success failure ->
            inlineLeafTypes failure (inlineLeafTypes success acc)

        Mono.FanOut _ edges fallback ->
            NE.foldr (\( _, d ) ac -> inlineLeafTypes d ac) (inlineLeafTypes fallback acc) edges



-- ====== COMPONENTS ======


{-| Types grouped by the meets between them. Two types are in one component when
a meet joins them, directly or through other types.

A type in one of those meets has a number in `ids`, one for all types with the
same layout key. `rep` gives the number that stands for a type's component, and
`members` the types of the component with that number.

-}
type alias Components =
    { ids : Mono.LayoutMap Int
    , rep : Dict Int Int
    , members : Dict Int (List Mono.MonoType)
    }


{-| Returns the components formed by those of `meets` that `keep` selects.
-}
components : (Meet -> Bool) -> List Meet -> Components
components keep meets =
    let
        selected =
            List.filter keep meets

        intern t ( ids, types, n ) =
            case Mono.layoutMapGet t ids of
                Just _ ->
                    ( ids, types, n )

                Nothing ->
                    ( Mono.layoutMapInsert t n ids, Dict.insert n t types, n + 1 )

        ( idOf, typeOfId, _ ) =
            List.foldl (\m acc -> intern m.b (intern m.a acc)) ( Mono.layoutMapEmpty, Dict.empty, 0 ) selected

        idFor t =
            Mono.layoutMapGet t idOf |> Maybe.withDefault -1

        adjacency : Dict Int (List Int)
        adjacency =
            List.foldl
                (\m d ->
                    let
                        ka =
                            idFor m.a

                        kb =
                            idFor m.b
                    in
                    d
                        |> Dict.update ka (\l -> Just (kb :: Maybe.withDefault [] l))
                        |> Dict.update kb (\l -> Just (ka :: Maybe.withDefault [] l))
                )
                Dict.empty
                selected

        flood : List Int -> Set Int -> Set Int
        flood stack seen =
            case stack of
                [] ->
                    seen

                k :: rest ->
                    if Set.member k seen then
                        flood rest seen

                    else
                        flood ((Dict.get k adjacency |> Maybe.withDefault []) ++ rest) (Set.insert k seen)

        ( rep, members ) =
            Dict.foldl
                (\k _ ( r, m ) ->
                    if Dict.member k r then
                        ( r, m )

                    else
                        let
                            comp =
                                flood [ k ] Set.empty
                        in
                        ( Set.foldl (\c rr -> Dict.insert c k rr) r comp
                        , Dict.insert k (Set.toList comp |> List.filterMap (\c -> Dict.get c typeOfId)) m
                        )
                )
                ( Dict.empty, Dict.empty )
                adjacency
    in
    { ids = idOf, rep = rep, members = members }


{-| Returns the types in `t`'s component, or `t` alone when no selected meet
involves it.
-}
componentOf : Components -> Mono.MonoType -> List Mono.MonoType
componentOf comps t =
    case Mono.layoutMapGet t comps.ids |> Maybe.andThen (\i -> Dict.get i comps.rep) of
        Just r ->
            Dict.get r comps.members |> Maybe.withDefault [ t ]

        Nothing ->
            [ t ]



-- ====== VALIDATION ======


{-| Checks the meets of a graph against two rules, and returns a message for each
meet that breaks one, at most 50.

The two types of an interior meet must have the same slot kind. A nullable type,
one listed in the `nullable` table of `Mono.ReprInfo`, must not meet another type,
at the root or inside. Only the meets of `collect` are checked.

-}
validate : Mono.MonoGraph -> List String
validate ((Mono.MonoGraph g) as graph) =
    let
        isNullable t =
            Mono.layoutMapMember t g.repr.nullable

        bad m =
            if not m.root && slotKindOf m.a /= slotKindOf m.b then
                Just
                    ("MONO_029 violation (spec " ++ String.fromInt m.spec ++ " " ++ m.site ++ "): interior slot kinds differ: "
                        ++ Mono.monoTypeToDebugString m.a
                        ++ " vs "
                        ++ Mono.monoTypeToDebugString m.b
                    )

            else if (isNullable m.a || isNullable m.b) && not (Mono.eqKeyLayout m.a m.b) then
                Just
                    ("MONO_033 violation (spec " ++ String.fromInt m.spec ++ " " ++ m.site ++ "): a nullable type meets another view: "
                        ++ Mono.toComparableLayoutType m.a
                        ++ " vs "
                        ++ Mono.toComparableLayoutType m.b
                    )

            else
                Nothing
    in
    collect graph
        |> List.filterMap bad
        |> List.take 50
