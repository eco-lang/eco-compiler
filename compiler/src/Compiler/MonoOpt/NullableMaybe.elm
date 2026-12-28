module Compiler.MonoOpt.NullableMaybe exposing
    ( admissiblePayload, censusClass
    , isMaybeType
    , NullStats, run, renderStats
    , Info, Choice, choose, rewriteStep, touchesNode, recordNullable, chosenInfos
    )

{-| `Just x` needs no heap object of its own where `x` can never be mistaken for
`Nothing`. This module chooses types for which that holds and prepares the graph
for them.

A type is _Maybe-shaped_ when it has two constructors, one without fields and
one with a single field, its _payload_. In the nullable representation the
constructor with the field is the payload itself, and the one without is a
constant word, the type's _null word_, that no value of the payload's type can
be. `Mono.NullWord` describes the kinds of null word.

The work has two parts. `choose` picks the nullable types and their null words,
and `recordNullable` puts them in the graph, where code generation finds how to
build and read the values. `rewriteStep` changes the decision trees of `case`
expressions: a bare payload has no constructor tag to test, so a test for the
constructor with the field becomes a test for the null word with its two
outcomes exchanged. `run` does all of this in a pass of its own, while the
separate functions let another pass do the rewriting in its own traversal.

@docs admissiblePayload, censusClass
@docs isMaybeType
@docs NullStats, run, renderStats
@docs Info, Choice, choose, rewriteStep, touchesNode, recordNullable, chosenInfos

-}

import Array
import Compiler.Core.Index as Index
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.DecisionTree.Test as Test
import Compiler.IR.Kernel.Visibility as Visibility
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.MonoOpt.KernelVisible as KernelVisible
import Compiler.Monomorphize.RepresentationMeets as RepresentationMeets
import Data.NonEmptyList as NE
import Dict
import Set


{-| Returns whether `t` is elm/core's `Maybe a` for some `a`.
-}
isMaybeType : Mono.MonoType -> Bool
isMaybeType t =
    case t of
        Mono.MCustom home name _ ->
            home == ModuleName.maybe && name == "Maybe"

        _ ->
            False


-- ====== NULL WORDS (plans/constructor-representation-followups.md F2) ======


{-| Returns whether `t` may be the payload of a nullable type. An Int, a Float, a
Char, a type variable and a kernel-owned type
(`Compiler.IR.Kernel.Visibility.isKernelOwned`) may not.
-}
admissiblePayload : Mono.MonoType -> Bool
admissiblePayload t =
    case t of
        Mono.MInt ->
            False

        Mono.MFloat ->
            False

        Mono.MChar ->
            False

        Mono.MVar _ _ ->
            False

        Mono.MCustom home name _ ->
            not (Visibility.isKernelOwned (ModuleName.toComparableCanonical home) name)

        _ ->
            True


{-| Returns a null word for each of the types `cands` that can have one, and the
types dropped because they cannot. Each candidate comes with its payload.

The _depth_ of a candidate is 0 when its payload is not a candidate, and otherwise
one more than that of its payload. Its null word is the spare word of level
`Mono.nullWordMaxIndex` less the depth. No value of the payload can be that word:

  - a nullable payload uses only the levels above it;
  - a word of a tagged union has the index of one of its constructors in the place
    of the level, and `Compiler.MonoOpt.TaggedUnions` tags no type with more than
    `Mono.nullWordMaxIndex - Mono.nullMaxDepth` of them;
  - any other value is a pointer, the Empty constant, a Bool or a null-cons word.

So the word depends on how deep the type is nested and on nothing else in the
program, not even on the payload's constructors.

A type is dropped for one of two reasons. Its payload, followed through nullable
payloads, may come back to the type itself: in `type L = N | C L`, `C N` would be
the same word as `N` whatever that word is. Or its depth would be above
`Mono.nullMaxDepth`.

A dropped type is represented in the ordinary way, which changes the depth of the
types that hold it, so the whole assignment starts again without it. A candidate has one
payload, so it is on at most one cycle, and the cycle does not depend on where the walk
enters it. The member dropped is the one of the cycle with the least layout key
(`Mono.toComparableLayoutType`). So whether a type is nullable depends only on the types its
payload leads to, whatever else is in `cands`.

-}
assignNullWords : List ( Mono.MonoType, Mono.MonoType ) -> ( Mono.LayoutMap Mono.NullWord, List Mono.MonoType )
assignNullWords cands =
    let
        attempt : List ( Mono.MonoType, Mono.MonoType ) -> List Mono.MonoType -> ( Mono.LayoutMap Mono.NullWord, List Mono.MonoType )
        attempt live dropped =
            let
                payloads : Mono.LayoutMap Mono.MonoType
                payloads =
                    List.foldl (\( k, payload ) acc -> Mono.layoutMapInsert k payload acc) Mono.layoutMapEmpty live

                -- `memo` holds the depths found so far, and `Err` names a candidate to drop. A type that is
                -- no candidate has depth -1.
                depthOf : Mono.LayoutSet -> Mono.LayoutMap Int -> Mono.MonoType -> Result Mono.MonoType ( Int, Mono.LayoutMap Int )
                depthOf visiting memo t =
                    case ( Mono.layoutMapGet t payloads, Mono.layoutMapGet t memo ) of
                        ( Nothing, _ ) ->
                            Ok ( -1, memo )

                        ( _, Just depth ) ->
                            Ok ( depth, memo )

                        ( Just payload, Nothing ) ->
                            if Mono.layoutSetMember t visiting then
                                Err (leastOfCycle payloads t)

                            else
                                depthOf (Mono.layoutSetInsert t visiting) memo payload
                                    |> Result.andThen
                                        (\( depth, m ) ->
                                            if depth >= Mono.nullMaxDepth then
                                                Err t

                                            else
                                                Ok ( depth + 1, Mono.layoutMapInsert t (depth + 1) m )
                                        )

                result : Result Mono.MonoType (Mono.LayoutMap Int)
                result =
                    List.foldl
                        (\( k, _ ) acc -> Result.andThen (\memo -> Result.map Tuple.second (depthOf Mono.layoutSetEmpty memo k)) acc)
                        (Ok Mono.layoutMapEmpty)
                        live
            in
            case result of
                Ok depths ->
                    ( Mono.layoutMapMap (\_ depth -> { nullCons = False, index = Mono.nullWordMaxIndex - depth }) depths, dropped )

                Err bad ->
                    attempt (List.filter (\( k, _ ) -> not (Mono.eqKeyLayout k bad)) live) (bad :: dropped)
    in
    attempt cands []


{-| Returns the member with the least layout key of the cycle that `start` is on, which its
payloads lead round through the candidates. `payloads` gives the payload of each candidate.
-}
leastOfCycle : Mono.LayoutMap Mono.MonoType -> Mono.MonoType -> Mono.MonoType
leastOfCycle payloads start =
    let
        go : Mono.MonoType -> Mono.MonoType -> String -> Mono.MonoType
        go t least leastKey =
            case Mono.layoutMapGet t payloads of
                Just payload ->
                    if Mono.eqKeyLayout payload start then
                        least

                    else
                        let
                            key : String
                            key =
                                Mono.toComparableLayoutType payload
                        in
                        if key < leastKey then
                            go payload payload key

                        else
                            go payload least leastKey

                Nothing ->
                    least
    in
    go start start (Mono.toComparableLayoutType start)


{-| Returns a label for the payload type `t` of a Maybe-shaped type: "adm" when
`admissiblePayload` accepts it and "inadm" when not. `choose` can still leave out a
type with an admissible payload.
-}
censusClass : Mono.MonoType -> String
censusClass t =
    if admissiblePayload t then
        "adm"

    else
        "inadm"


-- ====== THE PASS ======


{-| The counts of one choice of nullable types and of the rewrite that followed.

`candidates` counts the candidates of `choose`, before any of them is left out.
One that is left out is counted under the first reason that applies: `excludedKv`
if kernel code can see it, `excludedMeets` if it meets a differing type, and
`excludedRecursive` if it is left without a null word, because of a cycle or
because it is nested too deeply. `testsRewritten` also counts tests that were for the
constructor without fields already.

-}
type alias NullStats =
    { candidates : Int
    , nullable : Int
    , excludedKv : Int
    , excludedMeets : Int
    , excludedRecursive : Int
    , testsRewritten : Int
    }


{-| Returns the counts as one line of a report.
-}
renderStats : NullStats -> String
renderStats s =
    "nullable-maybe: "
        ++ String.fromInt s.nullable
        ++ " of "
        ++ String.fromInt s.candidates
        ++ " admissible types made nullable; excluded kernel-visible "
        ++ String.fromInt s.excludedKv
        ++ ", meeting another view "
        ++ String.fromInt s.excludedMeets
        ++ ", recursive "
        ++ String.fromInt s.excludedRecursive
        ++ "; rewrote "
        ++ String.fromInt s.testsRewritten
        ++ " decision-tree tests"


{-| What the rewrite needs to know of one nullable type: how it is represented,
and `nullIndex`, the index of the constructor without fields, which the rewritten
tests carry.
-}
type alias Info =
    { info : Mono.NullableInfo
    , nullIndex : Index.ZeroBased
    }


{-| Returns the two constructors of a Maybe-shaped type, the one without fields
first, whatever their order in `shapes`. Any other type gives `Nothing`.
-}
maybeShape : List Mono.CtorShape -> Maybe ( Mono.CtorShape, Mono.CtorShape )
maybeShape shapes =
    case shapes of
        [ a, b ] ->
            case ( a.fieldTypes, b.fieldTypes ) of
                ( [], [ _ ] ) ->
                    Just ( a, b )

                ( [ _ ], [] ) ->
                    Just ( b, a )

                _ ->
                    Nothing

        _ ->
            Nothing


{-| Returns the zero-based index with the value `n`. A negative `n` gives the first index.
-}
indexOf : Int -> Index.ZeroBased
indexOf n =
    List.foldl (\_ i -> Index.next i) Index.first (List.range 1 n)


{-| Chooses the nullable types of a graph, as `choose` does, records them in it,
and rewrites its decision trees, as `rewriteStep` does.

The expressions that build a value or read its payload are left as they are. They
take the nullable form in code generation, from the graph's `repr.nullable`. The
types in `kv` and `meets` must be written as this graph has them.

-}
run : { userTypes : Bool } -> KernelVisible.KvSet -> List RepresentationMeets.Meet -> Mono.MonoGraph -> ( Mono.MonoGraph, NullStats )
run opts kv meets (Mono.MonoGraph g) =
    let
        choice =
            choose opts kv meets g.ctorShapes

        ( nodes1, rewritten ) =
            if Mono.layoutMapIsEmpty choice.nullable then
                ( g.nodes, 0 )

            else
                Array.foldl
                    (\maybeNode ( acc, n ) ->
                        case maybeNode of
                            Just node ->
                                let
                                    ( node1, n1 ) =
                                        rewriteNode choice.nullable node n
                                in
                                ( Array.push (Just node1) acc, n1 )

                            Nothing ->
                                ( Array.push Nothing acc, n )
                    )
                    ( Array.empty, 0 )
                    g.nodes

        stats =
            choice.stats
    in
    ( recordNullable choice (Mono.MonoGraph { g | nodes = nodes1 })
    , { stats | testsRewritten = rewritten }
    )


{-| The nullable types chosen for a graph, with the counts of the choice, in which
`testsRewritten` is still 0.
-}
type alias Choice =
    { nullable : Mono.LayoutMap Info
    , stats : NullStats
    }


{-| Records the chosen nullable types in the graph's `repr.nullable`, which code
generation reads, in place of what was there.
-}
recordNullable : Choice -> Mono.MonoGraph -> Mono.MonoGraph
recordNullable choice (Mono.MonoGraph g) =
    let
        repr =
            g.repr
    in
    Mono.MonoGraph { g | repr = { repr | nullable = chosenInfos choice } }


{-| Returns the chosen nullable types, as `repr.nullable` holds them.
-}
chosenInfos : Choice -> Mono.LayoutMap Mono.NullableInfo
chosenInfos choice =
    Mono.layoutMapMap (\_ i -> i.info) choice.nullable


{-| Chooses the nullable types among the types of `ctorShapes`.

A candidate is a `Maybe`, or with `userTypes` another Maybe-shaped type that is
not kernel-owned, whose payload is an `admissiblePayload`. It is left out if:

  - `kv` holds it, so that kernel code may build or read it;
  - `meets` pairs it with a type of another layout key, since one value could then
    be read in two representations;
  - no null word can be found for it, because its payload leads back to it through
    nullable types or because it is nested too deeply.

`assignNullWords` gives the null words.

-}
choose : { userTypes : Bool } -> KernelVisible.KvSet -> List RepresentationMeets.Meet -> Mono.LayoutMap (List Mono.CtorShape) -> Choice
choose opts kv meets ctorShapes =
    let
        admissibleCands : List ( Mono.MonoType, ( Info, Mono.MonoType ) )
        admissibleCands =
            Mono.layoutMapFoldl
                (\key shapes acc ->
                    case ( key, maybeShape shapes ) of
                        ( Mono.MCustom home name _, Just ( nullShape, valueShape ) ) ->
                            let
                                payload =
                                    List.head valueShape.fieldTypes |> Maybe.withDefault Mono.MUnit

                                ok =
                                    admissiblePayload payload
                                        && (isMaybeType key
                                                || (opts.userTypes
                                                        && not (Visibility.isKernelOwned (ModuleName.toComparableCanonical home) name)
                                                   )
                                           )
                            in
                            if ok then
                                ( key
                                , ( { info =
                                        { nullCtor = nullShape.name
                                        , valueCtor = valueShape.name
                                        , nullWord = Mono.emptyNullWord
                                        , nullFirst = nullShape.tag < valueShape.tag
                                        }
                                    , nullIndex = indexOf nullShape.tag
                                    }
                                  , payload
                                  )
                                )
                                    :: acc

                            else
                                acc

                        _ ->
                            acc
                )
                []
                ctorShapes

        notKv =
            List.filter (\( key, _ ) -> not (KernelVisible.isVisibleInstance kv key)) admissibleCands

        candKeys =
            List.map Tuple.first notKv |> Mono.layoutSetFromList

        isCand t =
            case t of
                Mono.MCustom _ _ _ ->
                    Mono.layoutSetMember t candKeys

                _ ->
                    False

        excluded =
            List.foldl
                (\m acc ->
                    if (isCand m.a || isCand m.b) && not (Mono.eqKeyLayout m.a m.b) then
                        acc
                            |> (if isCand m.a then
                                    Mono.layoutSetInsert m.a

                                else
                                    identity
                               )
                            |> (if isCand m.b then
                                    Mono.layoutSetInsert m.b

                                else
                                    identity
                               )

                    else
                        acc
                )
                Mono.layoutSetEmpty
                meets

        unexcluded =
            List.filter (\( key, _ ) -> not (Mono.layoutSetMember key excluded)) notKv

        ( nullWords, recursive ) =
            assignNullWords (List.map (\( key, ( _, payload ) ) -> ( key, payload )) unexcluded)

        chosen =
            List.filterMap
                (\( key, ( info, _ ) ) ->
                    Mono.layoutMapGet key nullWords
                        |> Maybe.map
                            (\nullWord ->
                                let
                                    unplaced =
                                        info.info
                                in
                                ( key, { info | info = { unplaced | nullWord = nullWord } } )
                            )
                )
                unexcluded

        nullable : Mono.LayoutMap Info
        nullable =
            List.foldl (\( key, info ) acc -> Mono.layoutMapInsert key info acc) Mono.layoutMapEmpty chosen
    in
    { nullable = nullable
    , stats =
        { candidates = List.length admissibleCands
        , nullable = List.length chosen
        , excludedKv = List.length admissibleCands - List.length notKv
        , excludedMeets = List.length notKv - List.length unexcluded
        , excludedRecursive = List.length recursive
        , testsRewritten = 0
        }
    }


{-| Rewrites the decision trees in the body of a definition, a tail function or a
port, and returns `n` increased by the number of tests rewritten. Any other node
is returned as it is.
-}
rewriteNode : Mono.LayoutMap Info -> Mono.MonoNode -> Int -> ( Mono.MonoNode, Int )
rewriteNode nullable node n =
    let
        go expr cnt =
            Traverse.traverseExpr (rewriteCase (nullableAt nullable)) cnt expr
    in
    case node of
        Mono.MonoDefine expr t ->
            Tuple.mapFirst (\e -> Mono.MonoDefine e t) (go expr n)

        Mono.MonoTailFunc params expr t ->
            Tuple.mapFirst (\e -> Mono.MonoTailFunc params e t) (go expr n)

        Mono.MonoPortIncoming expr t ->
            Tuple.mapFirst (\e -> Mono.MonoPortIncoming e t) (go expr n)

        Mono.MonoPortOutgoing expr t ->
            Tuple.mapFirst (\e -> Mono.MonoPortOutgoing e t) (go expr n)

        _ ->
            ( node, n )


{-| Rewrites the decision tree of one `case` for the nullable types, as a step for
`Traverse.traverseExpr`. Returns `Nothing` when `expr` is not a `case` that tests
a nullable value, and `cnt` increased by the number of tests rewritten.

After the step each test on a nullable value is for the constructor without
fields, in a chain of its own. A `FanOut` on such a value becomes a `Chain`, and
a chain of several tests with such a value among them becomes nested chains of
one test each. The failure branch is then in the tree more than once, so a branch
body in it that holds a closure is moved into the jumps of the `case`.

`norm` is applied to a tested value's type before the type is looked up in
`nullable`. It lets the step run on a node whose types another rewrite in the
same traversal has yet to change.

-}
rewriteStep : (Mono.MonoType -> Mono.MonoType) -> Mono.LayoutMap Info -> Int -> Mono.MonoExpr -> ( Maybe Mono.MonoExpr, Int )
rewriteStep norm nullable cnt expr =
    if Mono.layoutMapIsEmpty nullable then
        ( Nothing, cnt )

    else
        rewriteCase (\path -> Mono.layoutMapGet (norm (Mono.dtPathType path)) nullable) cnt expr


{-| Returns whether `node` has a `case` whose decision tree tests a value of a
nullable type, so that `rewriteStep` can have something to do in it. The types are
looked up as they stand, as `rewriteStep identity` looks them up.
-}
touchesNode : Mono.LayoutMap Info -> Mono.MonoNode -> Bool
touchesNode nullable node =
    let
        hit path =
            Mono.layoutMapMember (Mono.dtPathType path) nullable

        deciderHits decider =
            case decider of
                Mono.Leaf _ ->
                    False

                Mono.Chain tests success failure ->
                    List.any (\( path, _ ) -> hit path) (NE.toList tests)
                        || deciderHits success
                        || deciderHits failure

                Mono.FanOut path edges fallback ->
                    hit path
                        || List.any (\( _, d ) -> deciderHits d) (NE.toList edges)
                        || deciderHits fallback

        exprHits expr =
            Traverse.foldExpr
                (\x found ->
                    found
                        || (case x of
                                Mono.MonoCase _ _ decider _ _ ->
                                    deciderHits decider

                                _ ->
                                    False
                           )
                )
                False
                expr
    in
    if Mono.layoutMapIsEmpty nullable then
        False

    else
        case node of
            Mono.MonoDefine expr _ ->
                exprHits expr

            Mono.MonoTailFunc _ expr _ ->
                exprHits expr

            Mono.MonoPortIncoming expr _ ->
                exprHits expr

            Mono.MonoPortOutgoing expr _ ->
                exprHits expr

            _ ->
                False


{-| Rewrites `expr` as `rewriteStep` describes, with `nullableAtPath` saying which
of the tested values are nullable. New jumps are numbered from one above the
highest number in the `case`.
-}
rewriteCase : (Mono.MonoDtPath -> Maybe Info) -> Int -> Mono.MonoExpr -> ( Maybe Mono.MonoExpr, Int )
rewriteCase nullableAtPath cnt expr =
    case expr of
        Mono.MonoCase label scrut decider jumps t ->
            let
                ( prepared, ( _, hoisted ) ) =
                    prepareChains nullableAtPath decider ( 1 + List.foldl (\( i, _ ) m -> max i m) -1 jumps, [] )

                ( decider1, cnt1 ) =
                    rewriteDecider nullableAtPath prepared cnt
            in
            if cnt1 == cnt then
                ( Nothing, cnt )

            else
                ( Just (Mono.MonoCase label scrut decider1 (jumps ++ List.reverse hoisted) t), cnt1 )

        _ ->
            ( Nothing, cnt )


{-| Gets a decision tree ready for `rewriteDecider`, which splits a chain of
several tests, at least one of them on a nullable value, into nested chains and
so puts the chain's failure branch in the tree once per test. An `Inline` leaf
that holds a closure would then be in the graph more than once, with one lambda id
for several closures. In the failure branch of such a chain each such leaf becomes
a `Jump` instead, which the copies share.

The state `st` is the number for the next new jump and the jumps made so far, the
latest first.

-}
prepareChains : (Mono.MonoDtPath -> Maybe Info) -> Mono.Decider Mono.MonoChoice -> ( Int, List ( Int, Mono.MonoExpr ) ) -> ( Mono.Decider Mono.MonoChoice, ( Int, List ( Int, Mono.MonoExpr ) ) )
prepareChains nullableAtPath decider st =
    case decider of
        Mono.Leaf _ ->
            ( decider, st )

        Mono.Chain tests success failure ->
            let
                ( success1, st1 ) =
                    prepareChains nullableAtPath success st

                ( failure1, st2 ) =
                    prepareChains nullableAtPath failure st1

                testList =
                    NE.toList tests
            in
            if List.length testList > 1 && List.any (\( p, _ ) -> nullableAtPath p /= Nothing) testList then
                let
                    ( failure2, st3 ) =
                        hoistClosures failure1 st2
                in
                ( Mono.Chain tests success1 failure2, st3 )

            else
                ( Mono.Chain tests success1 failure1, st2 )

        Mono.FanOut path edges fallback ->
            let
                ( edges1, st1 ) =
                    NE.foldr
                        (\( test, d ) ( acc, s1 ) ->
                            let
                                ( d1, s2 ) =
                                    prepareChains nullableAtPath d s1
                            in
                            ( ( test, d1 ) :: acc, s2 )
                        )
                        ( [], st )
                        edges

                ( fallback1, st2 ) =
                    prepareChains nullableAtPath fallback st1
            in
            case edges1 of
                first :: rest ->
                    ( Mono.FanOut path (NE.Nonempty first rest) fallback1, st2 )

                [] ->
                    ( decider, st )


{-| Replaces each `Inline` leaf that holds a closure by a `Jump` with a new number,
and adds its expression to the jumps in the state, which `prepareChains`
describes.
-}
hoistClosures : Mono.Decider Mono.MonoChoice -> ( Int, List ( Int, Mono.MonoExpr ) ) -> ( Mono.Decider Mono.MonoChoice, ( Int, List ( Int, Mono.MonoExpr ) ) )
hoistClosures decider (( next, hoisted ) as st) =
    case decider of
        Mono.Leaf (Mono.Inline e) ->
            if holdsClosure e then
                ( Mono.Leaf (Mono.Jump next), ( next + 1, ( next, e ) :: hoisted ) )

            else
                ( decider, st )

        Mono.Leaf (Mono.Jump _) ->
            ( decider, st )

        Mono.Chain tests success failure ->
            let
                ( success1, st1 ) =
                    hoistClosures success st

                ( failure1, st2 ) =
                    hoistClosures failure st1
            in
            ( Mono.Chain tests success1 failure1, st2 )

        Mono.FanOut path edges fallback ->
            let
                ( edges1, st1 ) =
                    NE.foldr
                        (\( test, d ) ( acc, s1 ) ->
                            let
                                ( d1, s2 ) =
                                    hoistClosures d s1
                            in
                            ( ( test, d1 ) :: acc, s2 )
                        )
                        ( [], st )
                        edges

                ( fallback1, st2 ) =
                    hoistClosures fallback st1
            in
            case edges1 of
                first :: rest ->
                    ( Mono.FanOut path (NE.Nonempty first rest) fallback1, st2 )

                [] ->
                    ( decider, st )


{-| Returns whether there is a `MonoClosure` anywhere in `e`.
-}
holdsClosure : Mono.MonoExpr -> Bool
holdsClosure e =
    Traverse.foldExpr
        (\x acc ->
            case x of
                Mono.MonoClosure _ _ _ ->
                    True

                _ ->
                    acc
        )
        False
        e


{-| Returns what is known of the nullable type of the value at `path`, if it has one.
-}
nullableAt : Mono.LayoutMap Info -> Mono.MonoDtPath -> Maybe Info
nullableAt nullable path =
    Mono.layoutMapGet (Mono.dtPathType path) nullable


{-| Returns the constructor test `test` changed to test for the constructor without
fields. A test of another kind is returned as it is.
-}
nullTestFor : Info -> Test.Test -> Test.Test
nullTestFor info test =
    case test of
        Test.IsCtor home _ _ numAlts ctorOpts ->
            Test.IsCtor home info.info.nullCtor info.nullIndex numAlts ctorOpts

        _ ->
            test


{-| Returns a test for the constructor without fields. The type's module and options
are taken from `test`, an edge of the `FanOut` that is being replaced, if it is a
constructor test.
-}
nullTestForFan : Info -> Test.FanTest -> Test.Test
nullTestForFan info test =
    case test of
        Test.FCtor home _ _ numAlts ctorOpts ->
            Test.IsCtor home info.info.nullCtor info.nullIndex numAlts ctorOpts

        _ ->
            Test.IsCtor ModuleName.maybe info.info.nullCtor info.nullIndex 2 Can.Normal


{-| Rewrites the tests on nullable values in a decision tree into tests for the
constructor without fields, and returns `cnt` increased by their number. The value
of a leaf is not looked at.
-}
rewriteDecider : (Mono.MonoDtPath -> Maybe Info) -> Mono.Decider a -> Int -> ( Mono.Decider a, Int )
rewriteDecider nullableAtPath decider cnt =
    case decider of
        Mono.Leaf _ ->
            ( decider, cnt )

        Mono.Chain tests success failure ->
            let
                ( success1, c1 ) =
                    rewriteDecider nullableAtPath success cnt

                ( failure1, c2 ) =
                    rewriteDecider nullableAtPath failure c1

                testList =
                    NE.toList tests
            in
            if List.any (\( p, _ ) -> nullableAtPath p /= Nothing) testList then
                buildChain nullableAtPath testList success1 failure1 c2

            else
                ( Mono.Chain tests success1 failure1, c2 )

        Mono.FanOut path edges fallback ->
            let
                ( fallback1, c1 ) =
                    rewriteDecider nullableAtPath fallback cnt

                ( edges1, c2 ) =
                    NE.foldr
                        (\( test, d ) ( acc, c ) ->
                            let
                                ( d1, c_ ) =
                                    rewriteDecider nullableAtPath d c
                            in
                            ( ( test, d1 ) :: acc, c_ )
                        )
                        ( [], c1 )
                        edges
            in
            case nullableAtPath path of
                Just info ->
                    let
                        edgeFor name =
                            List.filterMap
                                (\( test, d ) ->
                                    case test of
                                        Test.FCtor _ n _ _ _ ->
                                            if n == name then
                                                Just d

                                            else
                                                Nothing

                                        _ ->
                                            Nothing
                                )
                                edges1
                                |> List.head
                                |> Maybe.withDefault fallback1

                        firstTest =
                            case edges1 of
                                ( t, _ ) :: _ ->
                                    t

                                [] ->
                                    Test.FCtor ModuleName.maybe info.info.nullCtor info.nullIndex 2 Can.Normal
                    in
                    ( Mono.Chain (NE.Nonempty ( path, nullTestForFan info firstTest ) [])
                        (edgeFor info.info.nullCtor)
                        (edgeFor info.info.valueCtor)
                    , c2 + 1
                    )

                Nothing ->
                    case edges1 of
                        first :: rest ->
                            ( Mono.FanOut path (NE.Nonempty first rest) fallback1, c2 )

                        [] ->
                            ( decider, cnt )


{-| Builds nested chains of one test each that reach `success` when all of `tests`
pass and `failure` when one does not. A test on a nullable value for the
constructor with the field becomes a test for the other one, with its two branches
exchanged.
-}
buildChain : (Mono.MonoDtPath -> Maybe Info) -> List ( Mono.MonoDtPath, Test.Test ) -> Mono.Decider a -> Mono.Decider a -> Int -> ( Mono.Decider a, Int )
buildChain nullableAtPath tests success failure cnt =
    case tests of
        [] ->
            ( success, cnt )

        ( p, test ) :: rest ->
            let
                ( inner, c1 ) =
                    buildChain nullableAtPath rest success failure cnt
            in
            case ( nullableAtPath p, test ) of
                ( Just info, Test.IsCtor _ name _ _ _ ) ->
                    if name == info.info.nullCtor then
                        ( Mono.Chain (NE.Nonempty ( p, test ) []) inner failure, c1 + 1 )

                    else
                        ( Mono.Chain (NE.Nonempty ( p, nullTestFor info test ) []) failure inner, c1 + 1 )

                _ ->
                    ( Mono.Chain (NE.Nonempty ( p, test ) []) inner failure, c1 )
