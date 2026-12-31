module Compiler.GenerateMlir.HashedSpineRun exposing (Promotion, promote, census)

{-| Decides which functions of a program get a `$hashed` worker (`Compiler.GenerateMlir.HashedSpine`, which has
the terms used here), from a row for each, and counts for a report.

Unlike the other workers, this one is asked for by callers: a function gets it when some specialization
hashes its result. So the decision needs the rows of all specializations, and an edit of one function can give
another one a worker or take it away. The rows of the ones that have not changed can come from an earlier build.

@docs Promotion, promote, census

-}

import Array exposing (Array)
import Bitwise
import Compiler.Config as Config
import Compiler.GenerateMlir.HashedSpine as HashedSpine exposing (Eligible, LeafCall, Row, Template)
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Dict
import Kv exposing (Kv)


{-| Which specs get a `$hashed` worker.

`promoted` has for each of them the template to push into its body. `demanded` is
the number of specs that were candidates, the promoted ones included.

`conflicts` counts the times a candidate was reached again with a template that
differed from the one it had, and how many of those differed in more than their
source regions. Both are 0 unless `hashedCensus` is on or `test.permutePicks` has
the bit of value 1 set.

-}
type alias Promotion =
    { promoted : Reads.SpecTable Template
    , demanded : Int
    , conflicts : ( Int, Int )
    }


{-| Decides which specs get a `$hashed` worker, from the rows of the nodes, in two
passes. `constructors` gives the shape of the constructor that a spec is.

The first finds the candidates. A spec is one if it is called directly, with all
the arguments, by a leaf of a hashable argument of `Hash.hashed` or by a leaf of
another candidate's body. It must also be a closure or a `MonoTailFunc` with a
hashable result. Whether it has a `$sret` or `$psplit` worker too does not matter: each
worker is a function of its own, and whether the others exist depends on other callers.

The second keeps a candidate if a leaf of its body is a constructor call with
fields or calls a candidate that is kept, until no more are added. Two candidates
that only call each other are therefore not kept.

Nothing is promoted while `hashIntrinsic` or `hashedSpine` is off.

-}
promote : Config.EcoConfig -> Reads.SpecTable Mono.CtorShape -> Reads.SpecTable Row -> Promotion
promote config constructors rows =
    if not (config.hashIntrinsic && config.hashedSpine) then
        { promoted = Reads.derive (\_ _ -> Reads.Absent) rows, demanded = 0, conflicts = ( 0, 0 ) }

    else
        let
            seeds : List ( Mono.SpecId, Template )
            seeds =
                List.foldl (\( _, row ) acc -> row.seeds ++ acc) [] (Reads.wholeRows rows)

            eligible : Mono.SpecId -> Maybe Eligible
            eligible specId =
                Reads.wholeAnswer (Reads.ofSpec specId rows) |> Maybe.andThen .eligible

            -- A spec keeps the first template that reaches it. The choice should not show in
            -- the output, since `retarget` gives either template the spec's own result type.
            -- This setting takes the last one instead, so that a test can compare the two.
            lastWins =
                Bitwise.and config.test.permutePicks 1 /= 0

            demand : List ( Mono.SpecId, Template ) -> ( Kv Int ( Template, List LeafCall ), ( Int, Int ) ) -> ( Kv Int ( Template, List LeafCall ), ( Int, Int ) )
            demand work ( acc, ( nAny, nBeyond ) ) =
                case work of
                    [] ->
                        ( acc, ( nAny, nBeyond ) )

                    ( specId, template ) :: rest ->
                        case Kv.get specId acc of
                            Just ( prior, priorLeaves ) ->
                                if not (lastWins || config.hashedCensus) then
                                    demand rest ( acc, ( nAny, nBeyond ) )

                                else
                                    case eligible specId of
                                        Just { resultType } ->
                                            let
                                                other =
                                                    HashedSpine.retarget resultType template

                                                differs =
                                                    other /= prior

                                                beyond =
                                                    differs && not (sameButRegions other prior)

                                                counts =
                                                    ( if differs then
                                                        nAny + 1

                                                      else
                                                        nAny
                                                    , if beyond then
                                                        nBeyond + 1

                                                      else
                                                        nBeyond
                                                    )
                                            in
                                            if lastWins then
                                                demand rest ( Kv.insert specId ( other, priorLeaves ) acc, counts )

                                            else
                                                demand rest ( acc, counts )

                                        Nothing ->
                                            demand rest ( acc, ( nAny, nBeyond ) )

                            Nothing ->
                                case eligible specId of
                                    Just { resultType, leaves } ->
                                        let
                                            own =
                                                HashedSpine.retarget resultType template

                                            next =
                                                List.filterMap
                                                    (\leaf ->
                                                        if leaf.direct then
                                                            Just ( leaf.callee, own )

                                                        else
                                                            Nothing
                                                    )
                                                    leaves
                                        in
                                        demand (next ++ rest) ( Kv.insert specId ( own, leaves ) acc, ( nAny, nBeyond ) )

                                    Nothing ->
                                        demand rest ( acc, ( nAny, nBeyond ) )

            ( demanded, conflicts ) =
                demand seeds ( Kv.empty, ( 0, 0 ) )

            useful : Kv Int () -> ( Template, List LeafCall ) -> Bool
            useful soFar ( _, leaves ) =
                List.any (\leaf -> HashedSpine.isCtorCall constructors leaf.callee leaf.args || (leaf.direct && Kv.member leaf.callee soFar)) leaves

            keep : Kv Int () -> Kv Int ()
            keep soFar =
                let
                    next =
                        Kv.foldUnordered
                            (\specId entry acc ->
                                if not (Kv.member specId acc) && useful acc entry then
                                    Kv.insert specId () acc

                                else
                                    acc
                            )
                            soFar
                            demanded
                in
                if Kv.size next == Kv.size soFar then
                    soFar

                else
                    keep next

            kept =
                keep Kv.empty
        in
        { promoted =
            Reads.derive
                (\specId _ ->
                    case ( Kv.member specId kept, Kv.get specId demanded ) of
                        ( True, Just ( template, _ ) ) ->
                            Reads.Known template

                        _ ->
                            Reads.Absent
                )
                rows
        , demanded = Kv.size demanded
        , conflicts = conflicts
        }


{-| Returns whether two templates are equal apart from their source regions.
-}
sameButRegions : Template -> Template -> Bool
sameButRegions a b =
    let
        strip t =
            { t
                | region = b.region
                , func =
                    case t.func of
                        Mono.MonoVarKernel _ prefix home name ty ->
                            Mono.MonoVarKernel b.region prefix home name ty

                        other ->
                            other
            }
    in
    strip a == strip b


{-| Renders a census of the program's `Hash.hashed` calls, for the `hashedCensus`
report. It has a line for each kind of argument that occurs, with the number of
calls:

  - `ctor`, a constructor call with fields.
  - `spine`, an expression that `worthPushing` accepts.
  - `worker`, a direct call of a promoted spec.
  - `call`, any other direct call that runs its callee's code.
  - `spine-unslotted`, any other `let`, destructuring, `if` or `case`.
  - `other`, anything else.

Three lines follow, with the counts of `promotion`: the candidates, the promoted
specs and the template conflicts.

-}
census : Array (Maybe Mono.MonoNode) -> Reads.SpecTable Mono.CtorShape -> Promotion -> String
census nodes constructors promotion =
    let
        classify ( _, arg ) =
            if HashedSpine.isSlottableCtor constructors arg then
                "ctor"

            else if HashedSpine.worthPushing constructors promotion.promoted arg then
                "spine"

            else if HashedSpine.promotedCallee promotion.promoted arg /= Nothing then
                "worker"

            else if HashedSpine.directCallee arg /= Nothing then
                "call"

            else if HashedSpine.isSpineExpr arg then
                "spine-unslotted"

            else
                "other"

        counts =
            List.foldl (\call acc -> Dict.update (classify call) (\n -> Just (Maybe.withDefault 0 n + 1)) acc) Dict.empty (Array.foldl hashedCallsOfMaybe [] nodes)

        hashedCallsOfMaybe maybeNode acc =
            case maybeNode of
                Just node ->
                    HashedSpine.hashedCallsOf node acc

                Nothing ->
                    acc

        line ( key, n ) =
            "hashed-census: sites " ++ key ++ " " ++ String.fromInt n
    in
    String.join "\n"
        (List.map line (Dict.toList counts)
            ++ [ "hashed-census: specs demanded " ++ String.fromInt promotion.demanded
               , "hashed-census: specs promoted " ++ String.fromInt (Reads.countAll promotion.promoted)
               , "hashed-census: template conflicts " ++ String.fromInt (Tuple.first promotion.conflicts) ++ " beyond-region " ++ String.fromInt (Tuple.second promotion.conflicts)
               ]
        )
