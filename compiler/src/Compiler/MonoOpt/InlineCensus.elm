module Compiler.MonoOpt.InlineCensus exposing
    ( countClosures, residualTaxonomy
    , fnResultSiteCensus, functionResultCensus
    , reshapeCensus, reshapeReturnedUids
    )

{-| Counts of what is left in a program after the post-monomorphization inliner
(`Compiler.MonoOpt.InlineSimplify`), for the report of `inline.report`. The graph is left unchanged.

Each count goes over the whole program and reads the nodes directly. It means nothing on a part of one.
A build that writes a report runs every pass over everything.

A _residual closure_ is one that a partial inline or a partial beta reduction made; see the inliner.

@docs countClosures, residualTaxonomy
@docs fnResultSiteCensus, functionResultCensus
@docs reshapeCensus, reshapeReturnedUids

-}

import Array exposing (Array)
import Compiler.Config as Config
import Compiler.IR.Mono as Mono exposing (MonoExpr(..), MonoGraph(..), MonoNode(..))
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.MonoOpt.InlineSimplify as InlineSimplify
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Set


{-| Returns the number of closure expressions in the bodies of the graph's
`MonoDefine`, `MonoTailFunc` and port nodes, closures nested in other closures
included. A closure that is a `MonoDefine`'s whole body is the function itself
and is not counted, and neither are the expressions it captures.
-}
countClosures : MonoGraph -> Int
countClosures (MonoGraph { nodes }) =
    let
        countInExpr : MonoExpr -> Int
        countInExpr e =
            Traverse.foldExpr
                (\sub acc ->
                    case sub of
                        MonoClosure _ _ _ ->
                            acc + 1

                        _ ->
                            acc
                )
                0
                e

        countInNode : MonoNode -> Int
        countInNode node =
            case node of
                MonoDefine (MonoClosure _ body _) _ ->
                    countInExpr body

                MonoDefine expr _ ->
                    countInExpr expr

                MonoTailFunc _ expr _ ->
                    countInExpr expr

                MonoPortIncoming expr _ ->
                    countInExpr expr

                MonoPortOutgoing expr _ ->
                    countInExpr expr

                _ ->
                    0
    in
    Array.foldl
        (\maybeNode acc ->
            case maybeNode of
                Just node ->
                    acc + countInNode node

                Nothing ->
                    acc
        )
        0
        nodes


{-| Returns the closure expressions left in the graph, counted by where each is
used, largest count first.

The closures counted are those `countClosures` counts, except closures under a
record access. Each is put in a bucket by its position:

  - an argument of a call to a specialization: `arg-to-loopifiable` when the
    callee is a tail function that `inlineConfig` would let loopification copy,
    `arg-to-tailfunc` for any other tail function, `arg-to-ctor` for a
    constructor, `arg-to-global` for a `MonoDefine`, and `arg-to-other-spec`
    otherwise;
  - `arg-to-kernel` for an argument of a kernel, and `arg-to-local` for an
    argument of any other callee;
  - `stored-data` for an element of a list or tuple, or a field of a record or
    a record update;
  - `let-bound` for the bound expression of a `let` definition;
  - `captured` for a value another closure captures;
  - `callee` for the callee of a call;
  - `tailcall-arg` for an argument of a tail call;
  - `value` for the body of a node or of a closure, or the bound expression of
    a local tail function;
  - `other` for an `if` condition, or the record of a record update.

The body of a `let` or a destructuring, and the branches of an `if` or a case,
are counted in the bucket of the expression they belong to. The inside of a
record access is not walked.

-}
residualTaxonomy : Config.InlineConfig -> MonoGraph -> List ( String, Int )
residualTaxonomy inlineConfig (MonoGraph { nodes }) =
    let
        loopifiable : Array Bool
        loopifiable =
            Array.indexedMap (\specId node -> Maybe.andThen (InlineSimplify.loopifyInfoOf inlineConfig specId) node |> Maybe.map (\_ -> True) |> Maybe.withDefault False) nodes

        specKind : Int -> String
        specKind specId =
            case Array.get specId nodes of
                Just (Just (MonoTailFunc _ _ _)) ->
                    if Array.get specId loopifiable == Just True then
                        "arg-to-loopifiable"

                    else
                        "arg-to-tailfunc"

                Just (Just (MonoCtor _ _ _)) ->
                    "arg-to-ctor"

                Just (Just (MonoDefine _ _)) ->
                    "arg-to-global"

                _ ->
                    "arg-to-other-spec"

        bump bucket acc =
            Dict.insert bucket (1 + Maybe.withDefault 0 (Dict.get bucket acc)) acc

        -- `here` is the bucket a closure at this position is counted in.
        taxExpr : String -> MonoExpr -> Dict String Int -> Dict String Int
        taxExpr here expr acc =
            case expr of
                MonoClosure info body _ ->
                    let
                        acc1 =
                            bump here acc

                        acc2 =
                            List.foldl (\( _, ce, _ ) a -> taxExpr "captured" ce a) acc1 info.captures
                    in
                    taxExpr "value" body acc2

                MonoCall _ func args _ _ ->
                    let
                        argBucket =
                            case func of
                                MonoVarGlobal _ specId _ ->
                                    specKind specId

                                MonoVarKernel _ _ _ _ _ ->
                                    "arg-to-kernel"

                                _ ->
                                    "arg-to-local"

                        acc1 =
                            taxExpr "callee" func acc
                    in
                    List.foldl (taxExpr argBucket) acc1 args

                MonoLet def body _ ->
                    let
                        acc1 =
                            case def of
                                Mono.MonoDef _ bound ->
                                    taxExpr "let-bound" bound acc

                                Mono.MonoTailDef _ _ bound ->
                                    taxExpr "value" bound acc
                    in
                    taxExpr here body acc1

                MonoIf branches final _ ->
                    let
                        acc1 =
                            List.foldl (\( c, t ) a -> taxExpr "other" c (taxExpr here t a)) acc branches
                    in
                    taxExpr here final acc1

                MonoCase _ _ decider branches _ ->
                    let
                        acc1 =
                            taxDecider here decider acc
                    in
                    List.foldl (\( _, e ) a -> taxExpr here e a) acc1 branches

                MonoDestruct _ inner _ ->
                    taxExpr here inner acc

                MonoList _ items _ ->
                    List.foldl (taxExpr "stored-data") acc items

                MonoRecordCreate fields _ ->
                    List.foldl (\( _, e ) a -> taxExpr "stored-data" e a) acc fields

                MonoRecordUpdate inner updates _ ->
                    List.foldl (\( _, e ) a -> taxExpr "stored-data" e a) (taxExpr "other" inner acc) updates

                MonoTupleCreate _ items _ ->
                    List.foldl (taxExpr "stored-data") acc (Mono.tupleToList items)

                MonoTailCall _ entries _ ->
                    List.foldl (\( _, e ) a -> taxExpr "tailcall-arg" e a) acc entries

                _ ->
                    acc

        taxDecider here decider acc =
            case decider of
                Mono.Leaf (Mono.Inline e) ->
                    taxExpr here e acc

                Mono.Leaf (Mono.Jump _) ->
                    acc

                Mono.Chain _ success failure ->
                    taxDecider here failure (taxDecider here success acc)

                Mono.FanOut _ tests fallback ->
                    taxDecider here fallback (List.foldl (\( _, d ) a -> taxDecider here d a) acc (NE.toList tests))

        taxNode node acc =
            case node of
                MonoDefine (MonoClosure _ body _) _ ->
                    taxExpr "value" body acc

                MonoDefine expr _ ->
                    taxExpr "value" expr acc

                MonoTailFunc _ expr _ ->
                    taxExpr "value" expr acc

                MonoPortIncoming expr _ ->
                    taxExpr "value" expr acc

                MonoPortOutgoing expr _ ->
                    taxExpr "value" expr acc

                _ ->
                    acc
    in
    Array.foldl
        (\maybeNode acc ->
            case maybeNode of
                Just node ->
                    taxNode node acc

                Nothing ->
                    acc
        )
        Dict.empty
        nodes
        |> Dict.toList
        |> List.sortBy (\( _, n ) -> negate n)


{-| Returns, for each function-result specialization of `nodes`, how its
calls are used, as the bucket counts `functionResultCensus` describes. Every
function-result specialization has an entry, an empty one when it has no
counted calls.
-}
fnResultSiteCensus : Array (Maybe MonoNode) -> Dict Int (Dict String Int)
fnResultSiteCensus nodes =
    let
        fnResultSpecs : Dict Int Int
        fnResultSpecs =
            Array.foldl
                (\maybeNode ( acc, specId ) ->
                    case maybeNode of
                        Just (MonoDefine (MonoClosure info body _) _) ->
                            case Mono.typeOf body of
                                Mono.MFunction _ _ _ ->
                                    ( Dict.insert specId (List.length info.params) acc, specId + 1 )

                                _ ->
                                    ( acc, specId + 1 )

                        _ ->
                            ( acc, specId + 1 )
                )
                ( Dict.empty, 0 )
                nodes
                |> Tuple.first

        -- Every function-result spec gets an entry, possibly empty, so that the
        -- report can count them.
        emptyCensus : Dict Int (Dict String Int)
        emptyCensus =
            Dict.map (\_ _ -> Dict.empty) fnResultSpecs

        bump specId bucket acc =
            Dict.update specId
                (Maybe.map
                    (\d -> Dict.insert bucket (1 + Maybe.withDefault 0 (Dict.get bucket d)) d)
                )
                acc

        siteBucket here =
            case here of
                "callee" ->
                    "fnres-applied"

                "let-bound" ->
                    "fnres-let-bound"

                "arg" ->
                    "fnres-arg"

                "stored" ->
                    "fnres-stored"

                "value" ->
                    "fnres-returned"

                _ ->
                    "fnres-other"

        cenExpr : String -> MonoExpr -> Dict Int (Dict String Int) -> Dict Int (Dict String Int)
        cenExpr here expr acc =
            case expr of
                MonoCall _ func args _ _ ->
                    let
                        acc1 =
                            case func of
                                MonoVarGlobal _ specId _ ->
                                    case Dict.get specId fnResultSpecs of
                                        Just nParams ->
                                            if List.length args == nParams then
                                                bump specId (siteBucket here) acc

                                            else
                                                acc

                                        Nothing ->
                                            acc

                                _ ->
                                    acc

                        acc2 =
                            cenExpr "callee" func acc1
                    in
                    List.foldl (cenExpr "arg") acc2 args

                MonoClosure _ body _ ->
                    cenExpr "value" body acc

                MonoLet def body _ ->
                    let
                        acc1 =
                            case def of
                                Mono.MonoDef _ bound ->
                                    cenExpr "let-bound" bound acc

                                Mono.MonoTailDef _ _ bound ->
                                    cenExpr "value" bound acc
                    in
                    cenExpr here body acc1

                MonoIf branches final _ ->
                    let
                        acc1 =
                            List.foldl (\( c, t ) a -> cenExpr "other" c (cenExpr here t a)) acc branches
                    in
                    cenExpr here final acc1

                MonoCase _ _ decider branches _ ->
                    let
                        acc1 =
                            cenDecider here decider acc
                    in
                    List.foldl (\( _, e ) a -> cenExpr here e a) acc1 branches

                MonoDestruct _ inner _ ->
                    cenExpr here inner acc

                MonoList _ items _ ->
                    List.foldl (cenExpr "stored") acc items

                MonoRecordCreate fields _ ->
                    List.foldl (\( _, e ) a -> cenExpr "stored" e a) acc fields

                MonoRecordUpdate inner updates _ ->
                    List.foldl (\( _, e ) a -> cenExpr "stored" e a) (cenExpr "other" inner acc) updates

                MonoTupleCreate _ items _ ->
                    List.foldl (cenExpr "stored") acc (Mono.tupleToList items)

                MonoTailCall _ entries _ ->
                    List.foldl (\( _, e ) a -> cenExpr "arg" e a) acc entries

                _ ->
                    acc

        cenDecider here decider acc =
            case decider of
                Mono.Leaf (Mono.Inline e) ->
                    cenExpr here e acc

                Mono.Leaf (Mono.Jump _) ->
                    acc

                Mono.Chain _ success failure ->
                    cenDecider here failure (cenDecider here success acc)

                Mono.FanOut _ tests fallback ->
                    cenDecider here fallback (List.foldl (\( _, d ) a -> cenDecider here d a) acc (NE.toList tests))

        cenNode node acc =
            case node of
                MonoDefine (MonoClosure _ body _) _ ->
                    cenExpr "value" body acc

                MonoDefine expr _ ->
                    cenExpr "value" expr acc

                MonoTailFunc _ expr _ ->
                    cenExpr "value" expr acc

                _ ->
                    acc
    in
    Array.foldl
        (\maybeNode acc ->
            case maybeNode of
                Just node ->
                    cenNode node acc

                Nothing ->
                    acc
        )
        emptyCensus
        nodes


{-| Returns how the results of calls to function-result specializations are
used, counted over the whole graph, largest count first.

A _function-result specialization_ is a `MonoDefine` closure whose body has a
function type, `f : a -> (s -> r)`. A call to one counts when it passes exactly
as many arguments as the closure has parameters. Its result is counted in
`fnres-applied` when the call is itself called, `fnres-let-bound` when it is
bound by a `let`, `fnres-arg` when it is an argument of a call or tail call,
`fnres-stored` when it is an element of a list, tuple or record, or a field of
a record update, and `fnres-returned` when it is the body of a node, a closure
or a local tail function. A call in tail position of such an expression, under
a `let`, a destructuring, an `if` or a case, counts as that expression would.
Any other call counts in `fnres-other`. `fnres-specs` is the number of
function-result specializations.

Only the bodies of `MonoDefine` and `MonoTailFunc` nodes are walked, and not
the inside of a record access, nor the expressions a closure captures.

-}
functionResultCensus : MonoGraph -> List ( String, Int )
functionResultCensus (MonoGraph { nodes }) =
    let
        perSpec =
            fnResultSiteCensus nodes
    in
    Dict.foldl
        (\_ buckets acc ->
            Dict.foldl
                (\bucket n a -> Dict.insert bucket (n + Maybe.withDefault 0 (Dict.get bucket a)) a)
                acc
                buckets
        )
        (Dict.singleton "fnres-specs" (Dict.size perSpec))
        perSpec
        |> Dict.toList
        |> List.sortBy (\( _, n ) -> negate n)


{-| Returns the residual closures recorded in `cleared` (a `clearedMembers`
table) that `graph` still holds, counted by where each is:

  - `appliedSameFn`: the callee of a call;
  - `returned`: in tail position of a node's or closure's body, so that it is
    the value returned;
  - `storedOrMulti`: anywhere else, such as an argument, an element of data,
    a `let`'s bound expression, or an `if` condition.

Only residuals whose source closure had a lambda-set member are looked for:
the `RESHAPES|` keys are skipped. The bodies of `MonoDefine` and
`MonoTailFunc` nodes are walked, but not the expressions closures capture, nor
the inside of a residual found as a callee.

-}
reshapeCensus : Dict String Int -> Mono.MonoGraph -> Dict String Int
reshapeCensus cleared graph =
    Tuple.first (reshapeCensusGo cleared graph)


{-| Returns, in ascending order, the lambda uid of each residual closure
recorded in `cleared` (a `clearedMembers` table) that `graph` holds in tail
position: as the value a node's or closure's body returns. A uid appears once
for each such closure found.

Only residuals whose source closure had a lambda-set member are looked for, and
the walk is the one `reshapeCensus` describes.

-}
reshapeReturnedUids : Dict String Int -> Mono.MonoGraph -> List Int
reshapeReturnedUids cleared graph =
    reshapeCensusGo cleared graph
        |> Tuple.second
        |> List.sort


{-| Returns the counts `reshapeCensus` gives and the uids
`reshapeReturnedUids` gives, from one walk.
-}
reshapeCensusGo : Dict String Int -> Mono.MonoGraph -> ( Dict String Int, List Int )
reshapeCensusGo cleared (Mono.MonoGraph record) =
    let
        uids =
            Dict.foldl
                (\k _ acc ->
                    if String.startsWith "RESHAPES|" k then
                        acc

                    else
                        case String.split "|" k of
                            u :: _ ->
                                case String.toInt u of
                                    Just n ->
                                        Set.insert n acc

                                    Nothing ->
                                        acc

                            [] ->
                                acc
                )
                Set.empty
                cleared

        residualUid e =
            case e of
                MonoClosure info _ _ ->
                    if Set.member (InlineSimplify.lambdaUid info.lambdaId) uids then
                        Just (InlineSimplify.lambdaUid info.lambdaId)

                    else
                        Nothing

                _ ->
                    Nothing

        bump k ( d, us ) =
            ( Dict.update k (\v -> Just (1 + Maybe.withDefault 0 v)) d, us )

        -- A `returned` residual also has its uid recorded.
        bumpAt tail uid acc =
            case bump (posKey tail) acc of
                ( d, us ) ->
                    ( d
                    , if tail then
                        uid :: us

                      else
                        us
                    )

        goDef def acc =
            case def of
                Mono.MonoDef _ bound ->
                    go False bound acc

                Mono.MonoTailDef _ _ bound ->
                    go False bound acc

        goDecider tail d acc =
            case d of
                Mono.Leaf (Mono.Inline e) ->
                    go tail e acc

                Mono.Leaf (Mono.Jump _) ->
                    acc

                Mono.Chain _ ok no ->
                    goDecider tail no (goDecider tail ok acc)

                Mono.FanOut _ tests fb ->
                    goDecider tail
                        fb
                        (List.foldl (\( _, dd ) a -> goDecider tail dd a) acc (NE.toList tests))

        -- `tail`: this expression's value is the value of the enclosing node
        -- or closure body.
        go tail e acc =
            case e of
                MonoCall _ func args _ _ ->
                    let
                        accF =
                            case residualUid func of
                                Just _ ->
                                    bump "appliedSameFn" acc

                                Nothing ->
                                    go False func acc
                    in
                    List.foldl (go False) accF args

                MonoClosure info body _ ->
                    go True
                        body
                        (if Set.member (InlineSimplify.lambdaUid info.lambdaId) uids then
                            bumpAt tail (InlineSimplify.lambdaUid info.lambdaId) acc

                         else
                            acc
                        )

                MonoLet def body _ ->
                    go tail body (goDef def acc)

                MonoDestruct _ inner _ ->
                    go tail inner acc

                MonoIf branches final _ ->
                    go tail
                        final
                        (List.foldl (\( c, t ) a -> go tail t (go False c a)) acc branches)

                MonoCase _ _ decider branches _ ->
                    List.foldl (\( _, b ) a -> go tail b a) (goDecider tail decider acc) branches

                MonoList _ items _ ->
                    List.foldl (go False) acc items

                MonoTupleCreate _ items _ ->
                    List.foldl (go False) acc (Mono.tupleToList items)

                MonoRecordCreate fields _ ->
                    List.foldl (\( _, v ) a -> go False v a) acc fields

                MonoRecordAccess inner _ _ ->
                    go False inner acc

                MonoRecordUpdate inner ups _ ->
                    List.foldl (\( _, v ) a -> go False v a) (go False inner acc) ups

                MonoTailCall _ args _ ->
                    List.foldl (\( _, v ) a -> go False v a) acc args

                _ ->
                    acc

        posKey tail =
            if tail then
                "returned"

            else
                "storedOrMulti"
    in
    Array.foldl
        (\maybeNode acc ->
            case maybeNode of
                Just (MonoDefine expr _) ->
                    go True expr acc

                Just (MonoTailFunc _ expr _) ->
                    go True expr acc

                _ ->
                    acc
        )
        ( Dict.empty, [] )
        record.nodes
