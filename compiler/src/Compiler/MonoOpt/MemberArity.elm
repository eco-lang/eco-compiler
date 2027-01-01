module Compiler.MonoOpt.MemberArity exposing
    ( MemberArity(..), ParamCounts, Sources, arities, aritiesWhenAsked
    , SetClass(..), classify, setArity
    , Facts, factsOfNode, nodeArity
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

`arities` finds the arity of each member it can, from what the whole program says of it
(`Compiler.MonoOpt.MemberArityRun`).
`classify` looks up the members of one callee's set and says whether they agree,
and `setArity` gives the number they agree on.

@docs MemberArity, ParamCounts, Sources, arities, aritiesWhenAsked
@docs SetClass, classify, setArity
@docs Facts, factsOfNode, nodeArity

-}

import Compiler.Core.Id as Id
import Compiler.Core.Name exposing (Name)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.Traverse as MonoTraverse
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
with no node in the program.

-}
type MemberArity
    = Known ParamCounts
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


{-| A set of parameter counts.
-}
type alias ParamCounts =
    Set Int


{-| What the arities of members are made from. Each row is about the whole program, not about the nodes at hand.

  - `closures` has the parameter counts of the closures that carry a member, for each member that some closure carries.
  - `origins` says what a member stands for (`lssMemberOrigins`).
  - `globals` has for each global what each of its specializations shows, `Facts.own`.

-}
type alias Sources =
    { closures : Reads.MemberTable ParamCounts
    , origins : Reads.MemberTable Mono.MemberOrigin
    , globals : Reads.GlobalTable (List (Result String Int))
    }


{-| Returns what is known of the arity of each member.

The arities of a member that closures carry are their parameter counts. A member
that no closure carries, but `origins` describes, gets the arity of what it
stands for. For a global that is `Known` only if every specialization of it in
the program shows its arity. A member with neither is `Absent`.

-}
arities : Sources -> Reads.MemberTable MemberArity
arities =
    aritiesBy Reads.deriveMembers


{-| Returns a table that answers what the table of `arities` answers for each member, and finds the answer when the member is asked for
(`Reads.deriveMembersWhenAsked`).
-}
aritiesWhenAsked : Sources -> Reads.MemberTable MemberArity
aritiesWhenAsked =
    aritiesBy Reads.deriveMembersWhenAsked


aritiesBy :
    ((Int -> Reads.Read ParamCounts -> Reads.Read Mono.MemberOrigin -> Reads.Read MemberArity) -> Reads.MemberTable ParamCounts -> Reads.MemberTable Mono.MemberOrigin -> Reads.MemberTable MemberArity)
    -> Sources
    -> Reads.MemberTable MemberArity
aritiesBy derive sources =
    let
        globalArity : ModuleName.Canonical -> Name -> (Int -> Int) -> Reads.Read MemberArity
        globalArity home name left =
            case Reads.ofGlobal home name sources.globals of
                Reads.Known results ->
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
                        |> ofResult left

                Reads.Absent ->
                    Reads.Known (Unknown "noSpec")

                Reads.NotLoaded miss ->
                    Reads.NotLoaded miss

        ofResult : (Int -> Int) -> Result String ParamCounts -> Reads.Read MemberArity
        ofResult left result =
            case result of
                Ok xs ->
                    Reads.Known (Known (Set.map left xs))

                Err why ->
                    Reads.Known (Unknown why)

        originArity : Mono.MemberOrigin -> Reads.Read MemberArity
        originArity origin =
            case origin of
                Mono.OriginGlobal home name ->
                    globalArity home name identity

                Mono.OriginCtor home name ->
                    globalArity home name identity

                Mono.OriginKernel _ _ _ ->
                    Reads.Known KernelFlat

                Mono.OriginAccessor _ ->
                    Reads.Known (Known (Set.singleton 1))

                Mono.OriginPap home name k _ ->
                    globalArity home name (\a -> a - k)

        ofBoth : Int -> Reads.Read ParamCounts -> Reads.Read Mono.MemberOrigin -> Reads.Read MemberArity
        ofBoth _ closures origin =
            case closures of
                Reads.Known counts ->
                    Reads.Known (Known counts)

                Reads.Absent ->
                    case origin of
                        Reads.Known found ->
                            originArity found

                        Reads.Absent ->
                            Reads.Absent

                        Reads.NotLoaded miss ->
                            Reads.NotLoaded miss

                Reads.NotLoaded miss ->
                    Reads.NotLoaded miss
    in
    derive ofBoth sources.closures sources.origins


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
arities `arities` found. The answer is `Known`, or what is not loaded of all its members together, since one of them
can decide. A kernel member counts as taking all the
arguments of `calleeType`, over all its stages.
-}
classify : Reads.MemberTable MemberArity -> Mono.MonoType -> Reads.Read SetClass
classify table calleeType =
    case Mono.headAnno calleeType of
        Mono.LTop code ->
            Reads.Known (SetTop (Mono.topKindLabel code))

        Mono.LVar _ ->
            Reads.Known SetVar

        Mono.LPartial _ ->
            Reads.Known SetPartial

        Mono.LSet members ->
            let
                together : Result String ParamCounts -> Result String ParamCounts -> Result String ParamCounts
                together found acc =
                    case ( found, acc ) of
                        ( Ok xs, Ok ys ) ->
                            Ok (Set.union xs ys)

                        ( Err e, _ ) ->
                            Err e

                        ( _, Err e ) ->
                            Err e

                -- The first member of unknown arity gives the reason.
                resolved : ( Result String ParamCounts, Maybe Reads.Miss )
                resolved =
                    List.foldr
                        (\m ( acc, misses ) ->
                            case Reads.ofMember m table of
                                Reads.Known (Known xs) ->
                                    ( together (Ok xs) acc, misses )

                                Reads.Known KernelFlat ->
                                    ( together (Ok (Set.singleton (List.length (Tuple.first (Mono.decomposeFunctionType calleeType))))) acc, misses )

                                Reads.Known (Unknown why) ->
                                    ( together (Err why) acc, misses )

                                Reads.Absent ->
                                    ( together (Err "none") acc, misses )

                                Reads.NotLoaded miss ->
                                    ( acc, Just (Maybe.withDefault miss (Maybe.map (Reads.both miss) misses)) )
                        )
                        ( Ok Set.empty, Nothing )
                        members
            in
            case resolved of
                ( _, Just miss ) ->
                    Reads.NotLoaded miss

                ( Err why, Nothing ) ->
                    Reads.Known (SetUnresolved why)

                ( Ok set, Nothing ) ->
                    case Set.toList set of
                        [ arity ] ->
                            Reads.Known (SetAgree arity)

                        [] ->
                            Reads.Known SetEmpty

                        _ ->
                            Reads.Known SetDisagree


{-| Returns the arity `classify` gives as `SetAgree`, when it is at least 1, and
`Absent` for any other class.
-}
setArity : Reads.MemberTable MemberArity -> Mono.MonoType -> Reads.Read Int
setArity table calleeType =
    case classify table calleeType of
        Reads.Known (SetAgree n) ->
            if n >= 1 then
                Reads.Known n

            else
                Reads.Absent

        Reads.Known _ ->
            Reads.Absent

        Reads.Absent ->
            Reads.Absent

        Reads.NotLoaded miss ->
            Reads.NotLoaded miss
