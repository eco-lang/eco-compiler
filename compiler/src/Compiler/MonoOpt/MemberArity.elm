module Compiler.MonoOpt.MemberArity exposing
    ( MemberArity(..), memberArities
    , SetClass(..), classify, setArity
    , Facts, factsOfNode
    )

{-| A call that applies a function value to several arguments can be split in the
right place if it is known how many arguments the value takes at once, even when
it is not known which function the value is. This module works that number out
from the lambda set on the type of the called value.

A function's _first-stage arity_ is the number of arguments it takes before it
returns something, which may be another function. A complete lambda set
(`Mono.LSet`) lists, as integer _members_, the functions that can flow through
an arrow of a type. When all of them have the same first-stage arity, a call
through that arrow can split its arguments at that number.

`memberArities` finds the arity of each member it can, from the whole graph.
`classify` looks up the members of one callee's set and says whether they agree,
and `setArity` gives the number they agree on.

@docs MemberArity, memberArities
@docs SetClass, classify, setArity
@docs Facts, factsOfNode

-}

import Array
import Compiler.Core.Id as Id
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as MonoTraverse
import Dict exposing (Dict)
import Hash
import Set exposing (Set)


{-| What is known of one member's first-stage arity.

`Known` holds the arities found. There can be several, since closures or
specializations that share a member can differ.

`KernelFlat` is a kernel function. Its arity is the number of arguments its
type takes over all stages, so it depends on the type it is used at.

`Unknown` says why no arity was found, for reports: `define` for a global with
a specialization defined by something other than a function literal, `node` for
one with another kind of node that shows no arity, and `noSpec` for a global
with no node in the graph.

-}
type MemberArity
    = Known (Set Int)
    | KernelFlat
    | Unknown String


{-| What a node adds to the arities of members: the closures in it that carry a
member, as the member and its number of parameters, and the node's own arity, or
why it shows none. It is a function of the node alone.
-}
type alias Facts =
    { closures : List ( Int, Int )
    , own : Result String Int
    }


{-| Returns the facts of a node.

A closure carries the member its `lssMember` names, else its `srcLambda`, else
the single member of the lambda set on its type's outermost arrow.

-}
factsOfNode : Mono.MonoNode -> Facts
factsOfNode node =
    let
        fromClosures : List ( Int, Int ) -> Mono.MonoExpr -> List ( Int, Int )
        fromClosures acc e =
            case e of
                Mono.MonoClosure info _ tipe ->
                    case closureMember info tipe of
                        Just m ->
                            ( m, List.length info.params ) :: acc

                        Nothing ->
                            acc

                _ ->
                    acc
    in
    { closures =
        case node of
            Mono.MonoDefine e _ ->
                MonoTraverse.foldExprAccFirst fromClosures [] e

            Mono.MonoTailFunc _ e _ ->
                MonoTraverse.foldExprAccFirst fromClosures [] e

            Mono.MonoPortIncoming e _ ->
                MonoTraverse.foldExprAccFirst fromClosures [] e

            Mono.MonoPortOutgoing e _ ->
                MonoTraverse.foldExprAccFirst fromClosures [] e

            _ ->
                []
    , own = nodeArity node
    }


{-| Returns the member a closure of type `tipe` carries, if any.
-}
closureMember : Mono.ClosureInfo -> Mono.MonoType -> Maybe Int
closureMember info tipe =
    case info.lssMember of
        Just m ->
            Just m

        Nothing ->
            case info.srcLambda of
                Just m ->
                    Just (Id.toComparable m)

                Nothing ->
                    Mono.singletonHeadMember tipe


{-| Returns the number of parameters a node takes, or why it shows none.
-}
nodeArity : Mono.MonoNode -> Result String Int
nodeArity node =
    let
        flatArity : Mono.MonoType -> Int
        flatArity t =
            case t of
                Mono.MFunction _ argTypes result ->
                    List.length argTypes + flatArity (Hash.value result)

                _ ->
                    0
    in
    case node of
        Mono.MonoTailFunc ps _ _ ->
            Ok (List.length ps)

        Mono.MonoDefine (Mono.MonoClosure info _ _) _ ->
            Ok (List.length info.params)

        Mono.MonoPortIncoming (Mono.MonoClosure info _ _) _ ->
            Ok (List.length info.params)

        Mono.MonoPortOutgoing (Mono.MonoClosure info _ _) _ ->
            Ok (List.length info.params)

        Mono.MonoCtor _ shape _ ->
            Ok (List.length shape.fieldTypes)

        Mono.MonoExtern t ->
            Ok (flatArity t)

        Mono.MonoManagerLeaf _ t ->
            Ok (flatArity t)

        Mono.MonoDefine _ _ ->
            Err "define"

        _ ->
            Err "node"


{-| Returns what is known of the arity of each member found in the graph, by
member id: `ofFacts` of the facts of its nodes.

`Mono.clearLssTables` can empty `lssMemberOrigins`, so the graph must be read
before that.

-}
memberArities : Mono.MonoGraph -> Dict Int MemberArity
memberArities (Mono.MonoGraph mono) =
    ofFacts mono.registry mono.lssMemberOrigins (Array.map (Maybe.map factsOfNode) mono.nodes)


{-| Returns what is known of the arity of each member, by member id, from the facts
of the nodes, by SpecId.

The arities of a member that closures carry are their parameter counts. A member
that no closure carries, but `origins` describes, gets the arity of what it
stands for. For a global that is `Known` only if every specialization of it in
the graph shows its arity.

-}
ofFacts : Mono.SpecializationRegistry -> Dict Int Mono.MemberOrigin -> Array.Array (Maybe Facts) -> Dict Int MemberArity
ofFacts registry origins facts =
    let
        addKnown ( m, arity ) acc =
            Dict.update m
                (\old ->
                    case old of
                        Just (Known xs) ->
                            Just (Known (Set.insert arity xs))

                        _ ->
                            Just (Known (Set.singleton arity))
                )
                acc

        closureArities =
            Array.foldl
                (\maybeFacts acc ->
                    case maybeFacts of
                        Just f ->
                            List.foldl addKnown acc f.closures

                        Nothing ->
                            acc
                )
                Dict.empty
                facts

        -- Each global's node arities, by (home, name).
        globals =
            Array.foldl
                (\entry ( specId, acc ) ->
                    case ( entry, Array.get specId facts |> Maybe.andThen identity ) of
                        ( Just ( Mono.Global home name, _ ), Just f ) ->
                            ( specId + 1
                            , Dict.update ( ModuleName.toComparableCanonical home, name )
                                (\old -> Just (f.own :: Maybe.withDefault [] old))
                                acc
                            )

                        _ ->
                            ( specId + 1, acc )
                )
                ( 0, Dict.empty )
                registry.reverseMapping
                |> Tuple.second

        globalArity home name =
            case Dict.get ( ModuleName.toComparableCanonical home, name ) globals of
                Just results ->
                    List.foldl
                        (\r acc ->
                            case ( r, acc ) of
                                ( Ok a, Ok xs ) ->
                                    Ok (Set.insert a xs)

                                ( Err e, _ ) ->
                                    Err e

                                ( _, Err e ) ->
                                    Err e
                        )
                        (Ok Set.empty)
                        results

                Nothing ->
                    Err "noSpec"

        fromResult r =
            case r of
                Ok xs ->
                    Known xs

                Err why ->
                    Unknown why

        originArity origin =
            case origin of
                Mono.OriginGlobal home name ->
                    fromResult (globalArity home name)

                Mono.OriginCtor home name ->
                    fromResult (globalArity home name)

                Mono.OriginKernel _ _ _ ->
                    KernelFlat

                Mono.OriginAccessor _ ->
                    Known (Set.singleton 1)

                Mono.OriginPap home name k _ ->
                    fromResult (globalArity home name |> Result.map (Set.map (\a -> a - k)))
    in
    Dict.foldl
        (\m origin acc ->
            case Dict.get m acc of
                Just (Known _) ->
                    acc

                _ ->
                    Dict.insert m (originArity origin) acc
        )
        closureArities
        origins


{-| What the lambda set on the outermost arrow of a callee's type says about the
first-stage arity of the function called.

`SetTop`, `SetVar` and `SetPartial` are for a type with no complete set there:
its annotation is `Mono.LTop`, `Mono.LVar` or `Mono.LPartial`. `SetTop` carries
the label of the annotation's provenance code (`Mono.topKindLabel`). It also
stands for a type that is not a function.

`SetUnresolved` is a complete set with a member whose arity is not known. It
carries the reason in `Unknown`, or `none` for a member with no entry.

`SetEmpty` is a complete set with no members.

`SetDisagree` is a complete set in which every member's arity is known, but more
than one arity was found, in different members or in one.

`SetAgree` carries the one arity known for all the members. It can be less
than 1.

-}
type SetClass
    = SetTop String
    | SetVar
    | SetPartial
    | SetUnresolved String
    | SetEmpty
    | SetDisagree
    | SetAgree Int


{-| Classifies the lambda set on the outermost arrow of `calleeType`, given the
arities `memberArities` found. A kernel member counts as taking all the
arguments of `calleeType`, over all its stages.
-}
classify : Dict Int MemberArity -> Mono.MonoType -> SetClass
classify arities calleeType =
    case Mono.headAnno calleeType of
        Mono.LTop code ->
            SetTop (Mono.topKindLabel code)

        Mono.LVar _ ->
            SetVar

        Mono.LPartial _ ->
            SetPartial

        Mono.LSet members ->
            let
                memberSet m =
                    case Dict.get m arities of
                        Just (Known xs) ->
                            Ok xs

                        Just KernelFlat ->
                            Ok (Set.singleton (List.length (Tuple.first (Mono.decomposeFunctionType calleeType))))

                        Just (Unknown why) ->
                            Err why

                        Nothing ->
                            Err "none"

                resolved =
                    List.foldr
                        (\m acc ->
                            case ( memberSet m, acc ) of
                                ( Ok xs, Ok ys ) ->
                                    Ok (Set.union xs ys)

                                ( Err e, _ ) ->
                                    Err e

                                ( _, Err e ) ->
                                    Err e
                        )
                        (Ok Set.empty)
                        members
            in
            case resolved of
                Err why ->
                    SetUnresolved why

                Ok set ->
                    case Set.toList set of
                        [ arity ] ->
                            SetAgree arity

                        [] ->
                            SetEmpty

                        _ ->
                            SetDisagree


{-| Returns the arity `classify` gives as `SetAgree`, when it is at least 1, and
`Nothing` for any other class.
-}
setArity : Dict Int MemberArity -> Mono.MonoType -> Maybe Int
setArity arities calleeType =
    case classify arities calleeType of
        SetAgree n ->
            if n >= 1 then
                Just n

            else
                Nothing

        _ ->
            Nothing
