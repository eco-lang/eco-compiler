module Compiler.MonoOpt.Instances exposing
    ( Instance, Names, Row, rowsOfNode, specText, memberText
    , MemberInfo, LayoutGroup, siteFingerprint, repsOf, eqLayoutLists
    , Facts, Copy, factsOfNode, checkCopy
    , Fingerprint, instanceFingerprint
    )

{-| The closures of one node, as `Compiler.MonoOpt.AbiCloning` needs them to say which code a call through a
function value runs.

One source lambda can become many closures in the graph, its _instances_: the inliner copies
closures, and so does a specialization that is made at several types. A closure counts against
the member of a lambda set in its `lssMember`, or else its source lambda's id. A
closure with neither, whose own type names a single member, has an _adopted_
identity: nothing says that it is a copy of the member's code, so it _blocks_
the member.

A member has a _home_, the one specialization that `Compiler.MonoOpt.LambdaHomeRun` has found or made for it. Only
the closures there are what a call may be given. They are divided into _layout groups_ (`LayoutGroup`). The closures
of the member in any other node are only checked to be copies of them (`Copy`, `checkCopy`).

So everything here is found for each node alone, from the node and from three things about others: the homes, and the names
that write specializations and members in fingerprints. `Compiler.MonoOpt.AbiCloningRun` puts the `Facts` of all
nodes together.

A _fingerprint_ is a rendering of a closure that leaves out or renumbers details in which copies of the same code
differ. Two instances with the same one are interchangeable.


# Closures

@docs Instance, Names, Row, rowsOfNode, specText, memberText


# Members

@docs MemberInfo, LayoutGroup, siteFingerprint, repsOf, eqLayoutLists


# Facts of a node

@docs Facts, Copy, factsOfNode, checkCopy


# Fingerprints

@docs Fingerprint, instanceFingerprint

-}

import Compiler.Core.Id as Id
import Compiler.Core.Name exposing (Name)
import Compiler.IR.DecisionTree.Test as DT
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.StableNames as StableNames
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Hash exposing (Hashed)



-- ====== MEMBERS ======


{-| What is known of one member in the whole program: whether its sites may be stamped, and the
instances in its home in layout groups.

`buckets` files the groups under `siteFingerprint` keys. One key can cover
several groups, which `Mono.eqLayout` tells apart. A blocked member has no
buckets, and neither has one without a home, so that no call is given an instance of it: the choice
of one would be a fact of the whole program.

-}
type alias MemberInfo =
    { blocked : Bool
    , blockedBy : Maybe Mono.LambdaId -- an adopted closure; Nothing when the graph lists the member
    , buckets : Buckets
    }


{-| Layout groups by `siteFingerprint`.
-}
type alias Buckets =
    Dict String (List LayoutGroup)


{-| The instances of one member that share a parameter and return layout, with what
is known about whether a stamp naming `rep` is right for all of them.

`rep` is the first instance in the order `rowsOfNode` walks the member's home, and is
the one a stamp names. `paramCount` is the number of its parameters.
`unanimous` is whether every instance's capture types equal `rep`'s apart from
arrow annotations, and those of every copy elsewhere (`checkCopy`), and `charFree` whether `rep` has no `Char` capture.
`fpUnanimous` is whether every instance has `rep`'s fingerprint; it is kept up
to date only while it and `unanimous` are both `True`, and once either is
`False` the group is not used for a stamp. `repPrint` is `rep`'s fingerprint once
an instance has been compared with it, so that it is made once and not for each
instance, and `Nothing` before that.

-}
type alias LayoutGroup =
    { rep : Instance
    , paramCount : Int
    , unanimous : Bool
    , charFree : Bool
    , multi : Bool -- statistics only
    , fpUnanimous : Bool
    , repPrint : Maybe Fingerprint
    , count : Int -- statistics only
    }


{-| One closure as the index records it: its lambda id, its capture, parameter and
return types, the names its captures have in its body, the fingerprint of its code, and where it is.

`print` makes the fingerprint each time it is called. It walks the closure's whole
body, and most closures are alone in their layout group and never need one. As it is a
function, two instances cannot be compared with `==`. What it asks for and is not loaded comes with it.

`topLevelSpec` is the SpecId whose function this closure is emitted as, set
when the closure is the capture-free top-level expression of a definition or
port node, and `Nothing` otherwise (see `fastEvaluatorSpec` on `Mono.CallInfo`).

-}
type alias Instance =
    { lambdaId : Mono.LambdaId
    , captureTypes : List Mono.MonoType
    , captureNames : List Name
    , paramTypes : List Mono.MonoType
    , returnType : Mono.MonoType
    , print : () -> Reads.Noted Fingerprint
    , topLevelSpec : Maybe Mono.SpecId
    }


{-| A closure with a member, as a fact of the node that holds it: the member it
counts against, whether that identity is adopted (`instanceMember`), and the
instance. It is a function of the node and of the node's own SpecId alone.
-}
type alias Row =
    { member : Int
    , adopted : Bool
    , instance : Instance
    }


{-| The depth to which `siteFingerprint` renders each type. Layouts that agree to
this depth share a bucket key and are told apart by a full `Mono.eqLayout`
comparison, so a shared key costs a comparison, not a wrong stamp.
-}
fingerprintDepth : Int
fingerprintDepth =
    4


{-| Returns the bucket key for parameter types `params` and return type `ret`: each
type's `Mono.shallowLayoutKey` to `fingerprintDepth`.
-}
siteFingerprint : List Mono.MonoType -> Mono.MonoType -> String
siteFingerprint params ret =
    String.join "," (List.map (Mono.shallowLayoutKey fingerprintDepth) params)
        ++ "->"
        ++ Mono.shallowLayoutKey fingerprintDepth ret


{-| Returns the lambda id of the representative of each of a member's layout groups.
-}
repsOf : MemberInfo -> List Mono.LambdaId
repsOf mi =
    Dict.foldl
        (\_ groups acc -> List.foldl (\g a -> g.rep.lambdaId :: a) acc groups)
        []
        mi.buckets



-- ====== FACTS OF A NODE ======


{-| What a node says of the members whose closures it holds.

`homed` has the layout groups of each member whose home the node is. `copies` has the closures of the others. `adopted`
has each closure with an adopted identity, by the member that it blocks, in the order of `rowsOfNode`.

-}
type alias Facts =
    { homed : List ( Int, Buckets )
    , copies : List Copy
    , adopted : List ( Int, Mono.LambdaId )
    }


{-| A closure outside the home of its member, with what is compared of it: the types of its parameters, of its result and
of its captures, all without lambda sets (`Mono.widenSets`), and the names of its captures. A name that the inliner gave is
`Nothing`, since it says nothing about the capture. `homeless` tells that the member has no home at all.

It holds no SpecId and no lambda id. The only number of this build in it is `member`, for which the stable key is
the member's hash (`lssMemberHashes`).

-}
type alias Copy =
    { member : Int
    , homeless : Bool
    , params : List Mono.MonoType
    , result : Mono.MonoType
    , captures : List ( Maybe Name, Mono.MonoType )
    }


{-| Returns the facts of the node of a specialization. `homes` has the home of each member that has one.
-}
factsOfNode : { homes : Reads.MemberTable Mono.SpecId, names : Names } -> Mono.SpecId -> Mono.MonoNode -> Reads.Noted Facts
factsOfNode { homes, names } specId node =
    let
        copyOf : Bool -> Row -> Copy
        copyOf homeless { member, instance } =
            { member = member
            , homeless = homeless
            , params = List.map Mono.widenSets instance.paramTypes
            , result = Mono.widenSets instance.returnType
            , captures =
                List.map2
                    (\name tipe ->
                        ( if isRenamed name then
                            Nothing

                          else
                            Just name
                        , Mono.widenSets tipe
                        )
                    )
                    instance.captureNames
                    instance.captureTypes
            }

        sort : Row -> Sorted -> Sorted
        sort row acc =
            if row.adopted then
                { acc | adopted = ( row.member, row.instance.lambdaId ) :: acc.adopted }

            else
                case Reads.ofMember row.member homes of
                    Reads.Known home ->
                        if home == specId then
                            insertInstance row.instance (Maybe.withDefault Dict.empty (Dict.get row.member acc.homed))
                                |> Reads.andNotes acc.notes (\buckets notes -> { acc | homed = Dict.insert row.member buckets acc.homed, notes = notes })

                        else
                            { acc | copies = copyOf False row :: acc.copies }

                    Reads.Absent ->
                        { acc | copies = copyOf True row :: acc.copies }

                    Reads.NotLoaded miss ->
                        { acc | notes = Reads.note miss acc.notes }

        sorted : Sorted
        sorted =
            List.foldl sort { homed = Dict.empty, copies = [], adopted = [], notes = Reads.noNotes } (rowsOfNode names specId node)
    in
    Reads.noted sorted.notes
        { homed = Dict.toList sorted.homed
        , copies = sorted.copies
        , adopted = List.reverse sorted.adopted
        }


{-| The state of `factsOfNode`: the facts so far, the members that the node is the home of by their numbers, and what was asked
for and is not loaded.
-}
type alias Sorted =
    { homed : Dict Int Buckets
    , copies : List Copy
    , adopted : List ( Int, Mono.LambdaId )
    , notes : Reads.Notes
    }


{-| Checks a copy of a closure against the layout groups in the closure's home. A stamp
makes a call run the home's code with the values the copy captured, so the two must
capture the same in the same order (`capturesSame`). Where they do not, no call is
stamped with the group of the copy's signature. A copy of another signature
must agree with some group, or none is used.

The copies of a member can be checked in any order.

-}
checkCopy : Copy -> Buckets -> Buckets
checkCopy copy buckets =
    let
        spoil : LayoutGroup -> LayoutGroup
        spoil g =
            { g | unanimous = False }

        hasSignature : LayoutGroup -> Bool
        hasSignature g =
            eqLayoutLists g.rep.paramTypes copy.params && Mono.eqLayout g.rep.returnType copy.result

        groups : List LayoutGroup
        groups =
            List.concat (Dict.values buckets)

        change : (LayoutGroup -> LayoutGroup) -> Buckets
        change f =
            Dict.map (\_ -> List.map f) buckets
    in
    case List.filter hasSignature groups of
        own :: _ ->
            if capturesSame own.rep copy then
                buckets

            else
                change
                    (\g ->
                        if hasSignature g then
                            spoil g

                        else
                            g
                    )

        [] ->
            if List.any (\g -> capturesSame g.rep copy) groups then
                buckets

            else
                change spoil


{-| Returns whether an instance and a copy of it capture values of the same layouts, in the
same order as far as the names tell. The inliner may have given a capture a new
name in either of them, and then only its layout is compared.
-}
capturesSame : Instance -> Copy -> Bool
capturesSame instance copy =
    eqLayoutLists instance.captureTypes (List.map Tuple.second copy.captures)
        && List.all identity
            (List.map2
                (\name ( copied, _ ) -> copied == Nothing || copied == Just name || isRenamed name)
                instance.captureNames
                copy.captures
            )


{-| Tells whether the inliner has given a capture this name.
-}
isRenamed : Name -> Bool
isRenamed =
    StableNames.isInlineName



-- ====== CLOSURES ======


{-| Returns the rows of a node's closures, in the order `collectNode` walks them.
`names` writes the specializations and members in the fingerprints.
-}
rowsOfNode : Names -> Mono.SpecId -> Mono.MonoNode -> List Row
rowsOfNode names specId node =
    List.reverse (collectNode specId node { rows = [], names = names }).rows


{-| The state of `rowsOfNode`: the rows so far, last first.
-}
type alias Collect =
    { rows : List Row
    , names : Names
    }


{-| Adds the closures of one node to the rows. When a `MonoDefine` or port node's
whole expression is a closure, that closure is offered `specId` as its
`topLevelSpec` (see `collectRoot`). A `MonoTailFunc`'s expression is its body,
so a closure there is a nested one.
-}
collectNode : Mono.SpecId -> Mono.MonoNode -> Collect -> Collect
collectNode specId node acc =
    case node of
        Mono.MonoDefine expr _ ->
            collectRoot specId expr acc

        Mono.MonoPortIncoming expr _ ->
            collectRoot specId expr acc

        Mono.MonoPortOutgoing expr _ ->
            collectRoot specId expr acc

        Mono.MonoTailFunc _ expr _ ->
            collectGo expr acc

        Mono.MonoCtor _ _ _ ->
            acc

        Mono.MonoEnum _ _ _ _ ->
            acc

        Mono.MonoExtern _ ->
            acc

        Mono.MonoManagerLeaf _ _ ->
            acc


{-| Adds the closures in the whole expression of the node `specId` to the
rows. When the expression is itself a closure, it is offered `specId` as its
`topLevelSpec`, which `collectClosure` keeps only for a capture-free closure.
-}
collectRoot : Mono.SpecId -> Mono.MonoExpr -> Collect -> Collect
collectRoot specId expr acc =
    case expr of
        Mono.MonoClosure closureInfo body tipe ->
            collectClosure (Just specId) closureInfo body tipe acc

        _ ->
            collectGo expr acc


{-| Runs `collectClosure` on the closures in `expr`, at any depth, as nested ones.
-}
collectGo : Mono.MonoExpr -> Collect -> Collect
collectGo expr acc =
    case expr of
        Mono.MonoClosure closureInfo body tipe ->
            collectClosure Nothing closureInfo body tipe acc

        Mono.MonoCall _ func args _ _ ->
            List.foldl collectGo (collectGo func acc) args

        Mono.MonoTailCall _ args _ ->
            List.foldl (\( _, e ) a -> collectGo e a) acc args

        Mono.MonoIf branches final _ ->
            collectGo final (List.foldl (\( c, t ) a -> collectGo t (collectGo c a)) acc branches)

        Mono.MonoLet def body _ ->
            collectGo body (collectGoDef def acc)

        Mono.MonoDestruct _ inner _ ->
            collectGo inner acc

        Mono.MonoCase _ _ decider jumps _ ->
            List.foldl (\( _, e ) a -> collectGo e a) (collectGoDecider decider acc) jumps

        Mono.MonoList _ items _ ->
            List.foldl collectGo acc items

        Mono.MonoRecordCreate fields _ ->
            List.foldl (\( _, e ) a -> collectGo e a) acc fields

        Mono.MonoRecordAccess inner _ _ ->
            collectGo inner acc

        Mono.MonoRecordUpdate record updates _ ->
            List.foldl (\( _, e ) a -> collectGo e a) (collectGo record acc) updates

        Mono.MonoTupleCreate _ elements _ ->
            List.foldl collectGo acc (Mono.tupleToList elements)

        Mono.MonoLiteral _ _ ->
            acc

        Mono.MonoVarLocal _ _ ->
            acc

        Mono.MonoVarGlobal _ _ _ ->
            acc

        Mono.MonoVarKernel _ _ _ _ _ ->
            acc

        Mono.MonoUnit ->
            acc

        Mono.MonoAccessorValue _ _ _ ->
            acc


{-| Adds the row of one closure, of type `tipe`, when it has a member
(`instanceMember`), and does the same for the closures in its captures and body.

`topLevelSpec` is recorded on the instance only when the closure has no
captures.

-}
collectClosure : Maybe Mono.SpecId -> Mono.ClosureInfo -> Mono.MonoExpr -> Mono.MonoType -> Collect -> Collect
collectClosure topLevelSpec closureInfo body tipe acc =
    let
        -- A name of its own, so that `print` does not hold on to `acc`.
        names : Names
        names =
            acc.names

        rows : List Row
        rows =
            case instanceMember closureInfo tipe of
                Just ( m, isAdopted ) ->
                    { member = m
                    , adopted = isAdopted
                    , instance =
                        { lambdaId = closureInfo.lambdaId
                        , captureTypes = List.map (\( _, e, _ ) -> Mono.typeOf e) closureInfo.captures
                        , captureNames = List.map (\( n, _, _ ) -> n) closureInfo.captures
                        , paramTypes = List.map Tuple.second closureInfo.params
                        , returnType = Mono.typeOf body
                        , print = \() -> fingerprintWith (Stable names) closureInfo body
                        , topLevelSpec =
                            if List.isEmpty closureInfo.captures then
                                topLevelSpec

                            else
                                Nothing
                        }
                    }
                        :: acc.rows

                Nothing ->
                    acc.rows
    in
    List.foldl (\( _, e, _ ) a -> collectGo e a) { acc | rows = rows } closureInfo.captures
        |> collectGo body


{-| Adds the closures inside a let definition's expression to the rows.
-}
collectGoDef : Mono.MonoDef -> Collect -> Collect
collectGoDef def acc =
    case def of
        Mono.MonoDef _ e ->
            collectGo e acc

        Mono.MonoTailDef _ _ e ->
            collectGo e acc


{-| Adds the closures in a decision tree's inline leaves to the rows. Jump targets
are reached through the case's jump list instead.
-}
collectGoDecider : Mono.Decider Mono.MonoChoice -> Collect -> Collect
collectGoDecider decider acc =
    case decider of
        Mono.Leaf (Mono.Inline e) ->
            collectGo e acc

        Mono.Leaf (Mono.Jump _) ->
            acc

        Mono.Chain _ success failure ->
            collectGoDecider failure (collectGoDecider success acc)

        Mono.FanOut _ edges fallback ->
            collectGoDecider fallback (List.foldl (\( _, d ) a -> collectGoDecider d a) acc (NE.toList edges))


{-| Files an instance in `buckets`, under the key of its parameter types and return
type, joining or starting a layout group.
-}
insertInstance : Instance -> Buckets -> Reads.Noted Buckets
insertInstance inst buckets =
    let
        key : String
        key =
            siteFingerprint inst.paramTypes inst.returnType
    in
    joinGroup inst (Maybe.withDefault [] (Dict.get key buckets))
        |> Reads.map (\groups -> Dict.insert key groups buckets)


{-| Adds `inst` to the first group in `groups` with the same parameter and return
layout, or puts it in a new group of its own, last, as representative.

Joining a group marks it `multi` and, while `unanimous` and `fpUnanimous` both
hold, compares the instance's fingerprint with the representative's. No other
fingerprint is made.

-}
joinGroup : Instance -> List LayoutGroup -> Reads.Noted (List LayoutGroup)
joinGroup inst groups =
    case groups of
        [] ->
            Reads.known
                [ { rep = inst
                  , paramCount = List.length inst.paramTypes
                  , unanimous = True
                  , charFree = not (List.any ((==) Mono.MChar) inst.captureTypes)
                  , multi = False
                  , fpUnanimous = True
                  , repPrint = Nothing
                  , count = 1
                  }
                ]

        g :: rest ->
            if sameSignatureLayout g.rep inst then
                let
                    joined : LayoutGroup
                    joined =
                        { g | unanimous = g.unanimous && sameCaptureLayout g.rep inst, multi = True, count = g.count + 1 }
                in
                if joined.fpUnanimous && joined.unanimous then
                    (case g.repPrint of
                        Just made ->
                            Reads.known made

                        Nothing ->
                            g.rep.print ()
                    )
                        |> Reads.andNotes Reads.noNotes
                            (\repPrint notes ->
                                inst.print ()
                                    |> Reads.andNotes notes
                                        (\print after -> Reads.noted after ({ joined | fpUnanimous = print == repPrint, repPrint = Just repPrint } :: rest))
                            )

                else
                    Reads.known (joined :: rest)

            else
                Reads.map ((::) g) (joinGroup inst rest)


{-| Returns whether two instances' parameter and return types are the same apart
from arrow annotations.
-}
sameSignatureLayout : Instance -> Instance -> Bool
sameSignatureLayout a b =
    eqLayoutLists a.paramTypes b.paramTypes && Mono.eqLayout a.returnType b.returnType


{-| Returns whether two instances' capture types are the same apart from arrow
annotations.
-}
sameCaptureLayout : Instance -> Instance -> Bool
sameCaptureLayout a b =
    eqLayoutLists a.captureTypes b.captureTypes


{-| Returns whether two lists of types have the same length and are pairwise equal
apart from arrow annotations.
-}
eqLayoutLists : List Mono.MonoType -> List Mono.MonoType -> Bool
eqLayoutLists xs ys =
    case ( xs, ys ) of
        ( [], [] ) ->
            True

        ( x :: restX, y :: restY ) ->
            Mono.eqLayout x y && eqLayoutLists restX restY

        _ ->
            False


{-| Returns the member id a closure counts against, and whether that identity is
adopted, or `Nothing` for a closure that has no member and is not indexed.

The closure's `lssMember` is used when it has one, and its source lambda's id
otherwise. A closure with neither takes the member that the head annotation of
its own type names, when that annotation is an `LSet` of one member, and that
identity is adopted: only the closure's type links it to the member, so it need
not be a copy of the member's code.

-}
instanceMember : Mono.ClosureInfo -> Mono.MonoType -> Maybe ( Int, Bool )
instanceMember closureInfo tipe =
    case closureInfo.lssMember of
        Just m ->
            Just ( m, False )

        Nothing ->
            case closureInfo.srcLambda of
                Just m ->
                    Just ( Id.toComparable m, False )

                Nothing ->
                    Maybe.map (\m -> ( m, True )) (Mono.singletonHeadMember tipe)



-- ====== FINGERPRINT ======


{-| A rendering of a closure, from its header and body, for telling whether two
closures are copies of the same code (`instanceFingerprint`). Two fingerprints are
compared with `==`, and copies can have different ones.

`text` is the rendering with each type left out and `fpTypeMark` in its place.
`types` holds those types, last first, each as its `Mono.specKeyType`
representative, so no type is written out as text.

-}
type alias Fingerprint =
    { text : String
    , types : List (Hashed Mono.MonoType)
    }


{-| How the rows of a program's nodes write what a build numbers, so that a fingerprint does not depend on how this build
numbered it: `symbols` has the symbol of each specialization (`Compiler.IR.Mono.StableNames.symbolOf`), and `members` the
stable hash of each member and of each source lambda.
-}
type alias Names =
    { symbols : Reads.SpecTable String
    , members : Reads.MemberTable Int
    }


{-| What a fingerprint writes for a specialization and for a member: the numbers themselves, or names (`specText`,
`memberText`). Two fingerprints with numbers can be compared only within one graph.
-}
type Writing
    = Numbers
    | Stable Names


{-| Returns what a fingerprint writes for a specialization: its symbol, or, when it has none, `#` and its number, so that no two are
written alike. Notes when it is not known which of them.
-}
specText : Names -> Mono.SpecId -> Reads.Noted String
specText names specId =
    case Reads.ofSpec specId names.symbols of
        Reads.Known symbol ->
            Reads.known symbol

        Reads.Absent ->
            Reads.known ("#" ++ String.fromInt specId)

        Reads.NotLoaded miss ->
            Reads.withMiss miss (Reads.known "")


{-| Returns what a fingerprint writes for a member or a source lambda: its hash, or, when it has none, as every member is with
`names.stable` off, `#` and its number. Notes when it is not known which of them.
-}
memberText : Names -> Int -> Reads.Noted String
memberText names member =
    case Reads.ofMember member names.members of
        Reads.Known hash ->
            Reads.known (String.fromInt hash)

        Reads.Absent ->
            Reads.known ("#" ++ String.fromInt member)

        Reads.NotLoaded miss ->
            Reads.withMiss miss (Reads.known "")


{-| Returns the fingerprint of a closure, from its header and body, with
specializations and members written as their numbers. So it asks nothing about others.
-}
instanceFingerprint : Mono.ClosureInfo -> Mono.MonoExpr -> Fingerprint
instanceFingerprint info body =
    rendered (fingerprintState Numbers info body)


{-| Returns the fingerprint of a closure, from its header and body.

Local names, and the lambda ids of the closure and of the closures inside it,
are replaced by numbers in order of first appearance, so that a consistent
one-to-one renaming of the local names does not show. Types are held as their
`Mono.specKeyType` representatives, so types with one representative, such as
two that differ only in `LPartial` against `LSet`, count as the same.

Among what is not rendered are source regions, the closure's own type (the
types of closures inside it are), the home module of lambda ids, and the
`fastEvaluatorSpec` and `setArity` of each `CallInfo`. A lambda id that a
`CallInfo` refers to and that has not been numbered yet is written as `x`
followed by its uid. String and character literals are written without quotes.

-}
fingerprintWith : Writing -> Mono.ClosureInfo -> Mono.MonoExpr -> Reads.Noted Fingerprint
fingerprintWith writing info body =
    let
        (( _, _, ctx ) as state) =
            fingerprintState writing info body
    in
    Reads.noted ctx.notes (rendered state)


{-| Renders a closure, as `fingerprintWith` describes.
-}
fingerprintState : Writing -> Mono.ClosureInfo -> Mono.MonoExpr -> FpState
fingerprintState writing info body =
    fpClosureParts info body ( [], [], { writing = writing, notes = Reads.noNotes, lamMap = Dict.empty, nextLam = 0, nameMap = Dict.empty, nextName = 0 } )


{-| Returns the fingerprint that has been rendered.
-}
rendered : FpState -> Fingerprint
rendered ( frags, types, _ ) =
    { text = String.concat (List.reverse frags), types = types }


{-| Appends a local name as its number, numbering it on first appearance.
-}
fpName : String -> FpState -> FpState
fpName name ( acc, types, ctx ) =
    case Dict.get name ctx.nameMap of
        Just pos ->
            ( ("n" ++ String.fromInt pos) :: acc, types, ctx )

        Nothing ->
            ( ("n" ++ String.fromInt ctx.nextName) :: acc
            , types
            , { ctx | nameMap = Dict.insert name ctx.nextName ctx.nameMap, nextName = ctx.nextName + 1 }
            )


{-| The numbering built up while a fingerprint is rendered: the numbers given so
far to lambda ids and to local names, and the next of each to give.
-}
type alias FpCtx =
    { writing : Writing
    , notes : Reads.Notes -- what was asked for and is not loaded
    , lamMap : Dict Int Int -- lambda uid to its number
    , nextLam : Int
    , nameMap : Dict String Int -- local name to its number
    , nextName : Int
    }


{-| A fingerprint being built: its text fragments so far and its types so far,
each newest first, and the numbering.
-}
type alias FpState =
    ( List String, List (Hashed Mono.MonoType), FpCtx )


{-| Appends a fragment of text.
-}
fpStr : String -> FpState -> FpState
fpStr s ( acc, types, ctx ) =
    ( s :: acc, types, ctx )


{-| Appends a specialization, as the names in use write it.
-}
fpSpec : Mono.SpecId -> FpState -> FpState
fpSpec specId (( acc, types, ctx ) as st) =
    case ctx.writing of
        Numbers ->
            fpStr (String.fromInt specId) st

        Stable names ->
            specText names specId
                |> Reads.andNotes ctx.notes (\text notes -> ( text :: acc, types, { ctx | notes = notes } ))


{-| Appends a member or source lambda as the names in use write it, or `-` for
`Nothing`.
-}
fpMember : Maybe Int -> FpState -> FpState
fpMember member (( acc, types, ctx ) as st) =
    case ( member, ctx.writing ) of
        ( Nothing, _ ) ->
            fpStr "-" st

        ( Just m, Numbers ) ->
            fpStr (String.fromInt m) st

        ( Just m, Stable names ) ->
            memberText names m
                |> Reads.andNotes ctx.notes (\text notes -> ( text :: acc, types, { ctx | notes = notes } ))


{-| Appends a type: `fpTypeMark` to the text, and the type's `Mono.specKeyType`
representative to the types.
-}
fpTy : Mono.MonoType -> FpState -> FpState
fpTy t ( acc, types, ctx ) =
    ( fpTypeMark :: acc, Mono.hashChild (Mono.specKeyType t) :: types, ctx )


{-| The text that stands for a type in a fingerprint's `text`.
-}
fpTypeMark : String
fpTypeMark =
    "\u{0001}"


{-| Appends the lambda id of a closure being rendered as the next number, and
records the number for `fpLamRef`.
-}
fpLam : Mono.LambdaId -> FpState -> FpState
fpLam (Mono.AnonymousLambda _ uid) ( acc, types, ctx ) =
    ( ("l" ++ String.fromInt ctx.nextLam) :: acc
    , types
    , { ctx | lamMap = Dict.insert uid ctx.nextLam ctx.lamMap, nextLam = ctx.nextLam + 1 }
    )


{-| Appends a lambda id that a `CallInfo` refers to: its number when it has one,
and otherwise `x` followed by its raw uid.
-}
fpLamRef : Mono.LambdaId -> FpState -> FpState
fpLamRef (Mono.AnonymousLambda _ uid) (( _, _, ctx ) as st) =
    case Dict.get uid ctx.lamMap of
        Just pos ->
            fpStr ("l" ++ String.fromInt pos) st

        Nothing ->
            fpStr ("x" ++ String.fromInt uid) st


{-| Appends a closure's lambda id, source lambda, member, captures, parameters,
closure kind, capture ABI and body. Its type is not included.
-}
fpClosureParts : Mono.ClosureInfo -> Mono.MonoExpr -> FpState -> FpState
fpClosureParts info body st =
    st
        |> fpStr "Clo("
        |> fpLam info.lambdaId
        |> fpStr ";src="
        |> fpMember (Maybe.map Id.toComparable info.srcLambda)
        |> fpStr ";mem="
        |> fpMember info.lssMember
        |> fpStr ";caps=["
        |> fpCaps info.captures
        |> fpStr "];params=["
        |> fpParams info.params
        |> fpStr ("];ck=" ++ fpClosureKind info.closureKind ++ ";cabi=")
        |> fpCaptureAbi info.captureAbi
        |> fpStr ";"
        |> fpExpr body
        |> fpStr ")"


{-| Appends each capture's name, its flag and its expression.
-}
fpCaps : List ( String, Mono.MonoExpr, Bool ) -> FpState -> FpState
fpCaps caps st =
    List.foldl
        (\( n, e, b ) a ->
            a
                |> fpName n
                |> fpStr
                    (if b then
                        "!"

                     else
                        "="
                    )
                |> fpExpr e
                |> fpStr ","
        )
        st
        caps


{-| Appends each parameter's name and type.
-}
fpParams : List ( String, Mono.MonoType ) -> FpState -> FpState
fpParams params st =
    List.foldl (\( n, t ) a -> a |> fpName n |> fpStr ":" |> fpTy t |> fpStr ",") st params


{-| Renders an optional number, with `-` for `Nothing`.
-}
fpMaybeInt : Maybe Int -> String
fpMaybeInt m =
    case m of
        Just i ->
            String.fromInt i

        Nothing ->
            "-"


{-| Renders a closure kind, with `-` for `Nothing`.
-}
fpClosureKind : Mono.MaybeClosureKind -> String
fpClosureKind mck =
    case mck of
        Just (Mono.Known (Mono.ClosureKindId k)) ->
            "K" ++ String.fromInt k

        Nothing ->
            "-"


{-| Appends a capture ABI's capture, parameter and return types, or `-` for
`Nothing`.
-}
fpCaptureAbi : Maybe Mono.CaptureABI -> FpState -> FpState
fpCaptureAbi mabi st =
    case mabi of
        Nothing ->
            fpStr "-" st

        Just abi ->
            st
                |> fpStr "{c="
                |> fpTys abi.captureTypes
                |> fpStr ";p="
                |> fpTys abi.paramTypes
                |> fpStr ";r="
                |> fpTy abi.returnType
                |> fpStr "}"


{-| Appends each type of a list.
-}
fpTys : List Mono.MonoType -> FpState -> FpState
fpTys ts st =
    List.foldl (\t a -> a |> fpTy t |> fpStr ",") st ts


{-| Renders a list of numbers, separated by commas.
-}
fpInts : List Int -> String
fpInts xs =
    String.join "," (List.map String.fromInt xs)


{-| Appends every field of a `CallInfo` except `fastEvaluatorSpec` and the advisory
`setArity`.
-}
fpCallInfo : Mono.CallInfo -> FpState -> FpState
fpCallInfo ci st =
    st
        |> fpStr
            ((case ci.callModel of
                Mono.FlattenedExternal ->
                    "FE"

                Mono.StageCurried ->
                    "SC"
             )
                ++ "|sa="
                ++ fpInts ci.stageArities
                ++ (if ci.isSingleStageSaturated then
                        "|s1"

                    else
                        "|s0"
                   )
                ++ "|ir="
                ++ String.fromInt ci.initialRemaining
                ++ "|ra="
                ++ fpInts ci.remainingStageArities
                ++ "|ck="
                ++ fpClosureKind ci.closureKind
                ++ "|ca="
            )
        |> fpCaptureAbi ci.captureAbi
        |> fpStr "|fe="
        |> (\a ->
                case ci.fastEvaluator of
                    Just lid ->
                        fpLamRef lid a

                    Nothing ->
                        fpStr "-" a
           )
        |> fpStr
            ("|pp="
                ++ fpMaybeInt ci.fastPapPrefix
                ++ "|"
                ++ (case ci.callKind of
                        Mono.CallDirectKnownSegmentation ->
                            "KS"

                        Mono.CallDirectFlat ->
                            "DF"

                        Mono.CallGenericApply ->
                            "GA"

                        Mono.CallSegmentationUnknown ->
                            "SU"
                   )
                ++ "|rt="
            )
        |> fpTy ci.evaluatorReturnType
        -- After `EraseWrappers` the print type can be the only difference between
        -- `Debug.toString` at `String` and at an erased `Box String`, whose
        -- closures must not be interchanged.
        |> (\a ->
                case ci.printType of
                    Just pt ->
                        a |> fpStr "|pt=" |> fpTy pt

                    Nothing ->
                        a
           )
        |> (\a ->
                case ci.callbackStamp of
                    Just (Mono.CallbackLambda lid spec caps) ->
                        List.foldl fpTy
                            ((case spec of
                                Just specId ->
                                    a |> fpStr "|cb" |> fpSpec specId

                                Nothing ->
                                    a |> fpStr "|cb-"
                             )
                                |> fpStr "="
                                |> fpLamRef lid
                            )
                            caps

                    Just (Mono.CallbackSpec specId) ->
                        a |> fpStr "|cbs=" |> fpSpec specId

                    Just (Mono.CallbackPap specId bound) ->
                        List.foldl fpTy (a |> fpStr "|cbp=" |> fpSpec specId |> fpStr ":") bound

                    Nothing ->
                        a
           )


{-| Appends an expression, with the type of each node that has one, leaving out
regions.
-}
fpExpr : Mono.MonoExpr -> FpState -> FpState
fpExpr expr st =
    case expr of
        Mono.MonoLiteral lit t ->
            st |> fpStr ("Li(" ++ fpLit lit ++ "):") |> fpTy t

        Mono.MonoVarLocal name t ->
            st |> fpStr "VL(" |> fpName name |> fpStr "):" |> fpTy t

        Mono.MonoVarGlobal _ specId t ->
            st |> fpStr "VG(" |> fpSpec specId |> fpStr "):" |> fpTy t

        Mono.MonoVarKernel _ prefix home name t ->
            st |> fpStr ("VK(" ++ prefix ++ "." ++ home ++ "." ++ name ++ "):") |> fpTy t

        Mono.MonoList _ items t ->
            st |> fpStr "Ls[" |> fpExprs items |> fpStr "]:" |> fpTy t

        Mono.MonoClosure info body t ->
            st |> fpClosureParts info body |> fpStr ":" |> fpTy t

        Mono.MonoCall _ func args t callInfo ->
            st
                |> fpStr "Ca("
                |> fpExpr func
                |> fpStr ",["
                |> fpExprs args
                |> fpStr "];ci="
                |> fpCallInfo callInfo
                |> fpStr "):"
                |> fpTy t

        Mono.MonoTailCall name args t ->
            st
                |> fpStr "TC("
                |> fpName name
                |> fpStr ",["
                |> (\a -> List.foldl (\( n, e ) acc -> acc |> fpName n |> fpStr "=" |> fpExpr e |> fpStr ",") a args)
                |> fpStr "]):"
                |> fpTy t

        Mono.MonoIf branches final t ->
            st
                |> fpStr "If(["
                |> (\a -> List.foldl (\( c, b ) acc -> acc |> fpExpr c |> fpStr "->" |> fpExpr b |> fpStr ";") a branches)
                |> fpStr "],"
                |> fpExpr final
                |> fpStr "):"
                |> fpTy t

        Mono.MonoLet def body t ->
            st |> fpStr "Le(" |> fpDef def |> fpStr "," |> fpExpr body |> fpStr "):" |> fpTy t

        Mono.MonoDestruct dtor body t ->
            st |> fpStr "De(" |> fpDtor dtor |> fpStr "," |> fpExpr body |> fpStr "):" |> fpTy t

        Mono.MonoCase n1 n2 decider jumps t ->
            st
                |> fpStr "Cs("
                |> fpName n1
                |> fpStr ","
                |> fpName n2
                |> fpStr ","
                |> fpDecider decider
                |> fpStr ",j=["
                |> (\a -> List.foldl (\( i, e ) acc -> acc |> fpStr (String.fromInt i ++ "=") |> fpExpr e |> fpStr ",") a jumps)
                |> fpStr "]):"
                |> fpTy t

        Mono.MonoRecordCreate fields t ->
            st |> fpStr "Rc[" |> fpNamedExprs fields |> fpStr "]:" |> fpTy t

        Mono.MonoRecordAccess record name t ->
            st |> fpStr "Ra(" |> fpExpr record |> fpStr ("." ++ name ++ "):") |> fpTy t

        Mono.MonoRecordUpdate record updates t ->
            st |> fpStr "Ru(" |> fpExpr record |> fpStr ",[" |> fpNamedExprs updates |> fpStr "]):" |> fpTy t

        Mono.MonoTupleCreate _ items t ->
            st |> fpStr "Tu[" |> fpExprs (Mono.tupleToList items) |> fpStr "]:" |> fpTy t

        Mono.MonoUnit ->
            fpStr "U" st

        Mono.MonoAccessorValue _ name t ->
            st |> fpStr ("Av(" ++ name ++ "):") |> fpTy t


{-| Appends each expression of a list.
-}
fpExprs : List Mono.MonoExpr -> FpState -> FpState
fpExprs items st =
    List.foldl (\e a -> a |> fpExpr e |> fpStr ",") st items


{-| Appends each field name, as written, and its expression.
-}
fpNamedExprs : List ( String, Mono.MonoExpr ) -> FpState -> FpState
fpNamedExprs fields st =
    List.foldl (\( n, e ) a -> a |> fpStr (n ++ "=") |> fpExpr e |> fpStr ",") st fields


{-| Renders a literal behind a one-letter tag. Strings and characters are written
as they are, without quotes.
-}
fpLit : Mono.Literal -> String
fpLit lit =
    case lit of
        Mono.LBool b ->
            if b then
                "BT"

            else
                "BF"

        Mono.LInt i ->
            "I" ++ String.fromInt i

        Mono.LFloat f ->
            "F" ++ String.fromFloat f

        Mono.LChar c ->
            "C" ++ c

        Mono.LStr s ->
            "S" ++ s


{-| Appends a let definition: its name, a tail definition's parameters, and its
expression.
-}
fpDef : Mono.MonoDef -> FpState -> FpState
fpDef def st =
    case def of
        Mono.MonoDef name e ->
            st |> fpName name |> fpStr "=" |> fpExpr e

        Mono.MonoTailDef name params e ->
            st |> fpName name |> fpStr "([" |> fpParams params |> fpStr "])=" |> fpExpr e


{-| Appends a destructuring binding: the name it binds, the path it reads, and its
type.
-}
fpDtor : Mono.MonoDestructor -> FpState -> FpState
fpDtor (Mono.MonoDestructor name path t) st =
    st |> fpName name |> fpStr "<-" |> fpPath path |> fpStr ":" |> fpTy t


{-| Appends a destructuring path.
-}
fpPath : Mono.MonoPath -> FpState -> FpState
fpPath path st =
    case path of
        Mono.MonoIndex i ck t sub ->
            st |> fpStr ("Ix" ++ String.fromInt i ++ fpContainer ck ++ ":") |> fpTy t |> fpStr "." |> fpPath sub

        Mono.MonoField name t sub ->
            st |> fpStr ("Fd" ++ name ++ ":") |> fpTy t |> fpStr "." |> fpPath sub

        Mono.MonoUnbox t sub ->
            st |> fpStr "Ub:" |> fpTy t |> fpStr "." |> fpPath sub

        Mono.MonoRoot name t ->
            st |> fpStr "Rt" |> fpName name |> fpStr ":" |> fpTy t


{-| Renders a container kind.
-}
fpContainer : Mono.ContainerKind -> String
fpContainer ck =
    case ck of
        Mono.ListContainer ->
            "@L"

        Mono.Tuple2Container ->
            "@2"

        Mono.Tuple3Container ->
            "@3"

        Mono.CustomContainer n ->
            "@C" ++ n


{-| Appends a decision tree, rendering its tests with `DT.testToComparable`.
-}
fpDecider : Mono.Decider Mono.MonoChoice -> FpState -> FpState
fpDecider decider st =
    case decider of
        Mono.Leaf choice ->
            st |> fpStr "Lf(" |> fpChoice choice |> fpStr ")"

        Mono.Chain tests success failure ->
            st
                |> fpStr "Ch(["
                |> (\a -> List.foldl (\( p, t ) acc -> acc |> fpDtPath p |> fpStr ("?" ++ DT.testToComparable t ++ ";")) a (NE.toList tests))
                |> fpStr "],"
                |> fpDecider success
                |> fpStr ","
                |> fpDecider failure
                |> fpStr ")"

        Mono.FanOut path edges fallback ->
            st
                |> fpStr "Fo("
                |> fpDtPath path
                |> fpStr ",["
                |> (\a -> List.foldl (\( t, d ) acc -> acc |> fpStr (DT.testToComparable (DT.fromFanTest t) ++ "->") |> fpDecider d |> fpStr ";") a (NE.toList edges))
                |> fpStr "],"
                |> fpDecider fallback
                |> fpStr ")"


{-| Appends a decision-tree leaf: an inline expression or a jump number.
-}
fpChoice : Mono.MonoChoice -> FpState -> FpState
fpChoice choice st =
    case choice of
        Mono.Inline e ->
            st |> fpStr "In(" |> fpExpr e |> fpStr ")"

        Mono.Jump j ->
            fpStr ("Jm" ++ String.fromInt j) st


{-| Appends a decision-tree path.
-}
fpDtPath : Mono.MonoDtPath -> FpState -> FpState
fpDtPath path st =
    case path of
        Mono.DtRoot name t ->
            st |> fpStr "dR" |> fpName name |> fpStr ":" |> fpTy t

        Mono.DtIndex i ck t sub ->
            st |> fpStr ("dI" ++ String.fromInt i ++ fpContainer ck ++ ":") |> fpTy t |> fpStr "." |> fpDtPath sub

        Mono.DtUnbox t sub ->
            st |> fpStr "dU:" |> fpTy t |> fpStr "." |> fpDtPath sub
