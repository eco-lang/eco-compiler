module Compiler.GenerateMlir.Units exposing
    ( UnitId, unitLabel, sharedUnit, linkUnit, typeDescUnit
    , Plan, plan, unitOfSymbol
    , bucketSpecs, syntheticPoolUnits, hoistPoolUnits, typeDescPoolUnits, bucketCount
    , opSymbol, sortOps
    , Census, emptyCensus, addUnitCensus, renderSizes
    )

{-| The output units of the MLIR module
(plans/incremental-front-end-04-mlir-fragment-cache.md, "The unit", step C1).

The front end's output is cut into units, so that a later step can cache each
unit's code separately. A unit is a pure function of the program and its stable
symbols (NAME\_001), never of SpecIds, discovery order or cache history:

  - a spec whose home is a module of the project or of a package goes to one
    of `k` hash buckets of its home module, where `k` is the least power of two
    with `k * bucketSpecs` at least the module's spec count, and the bucket is
    the `StableHash` of the spec's symbol modulo `k`. When the count crosses a
    power of two, bucket `b` splits into `b` and `b + k`;
  - a record accessor, or a spec whose home is a module of the kernel package,
    goes to the synthetic pool of `syntheticPoolUnits` units, by the hash of
    its symbol;
  - a constant hoisted by `Compiler.MonoOpt.CafHoist` (home `eco/hoisted`) goes
    to the hoist pool of `hoistPoolUnits` units, by the hash of its symbol;
  - a CAF that global optimization split off a define (`X_caf_$_H`, owner
    `X_$_H`, `StableNames.insertCafTag`) goes with its owner, and is not
    counted in the module's spec count;
  - everything code generation emits for a spec (its function, its CAF slot,
    its `$sret`, `$psplit` and `$hashed` workers, the lambdas and local
    functions its code queues) goes to the spec's unit;
  - with units emitted as fragments of their own (`Config.bundleOn`, step
    C2), the kernel declarations go to every unit that uses them, and the type
    descriptors to the descriptor pool of `typeDescPoolUnits` units, by the
    hash of the descriptor's symbol (`typeDescUnit`; D6: carried by every unit
    that uses them, they came to 114,281 copies of 10,788 descriptors on the
    self-compile, doubling the output); without, both go to the `sharedUnit`;
  - the entry function `@main` and the port registration function go to the
    `linkUnit`.

The module is emitted unit by unit in `UnitId` order (the link unit last), and
within a unit by symbol (`sortOps`), so the order of the output depends only on
the program, never on the order its specs were discovered in.

@docs UnitId, unitLabel, sharedUnit, linkUnit, typeDescUnit
@docs Plan, plan, unitOfSymbol
@docs bucketSpecs, syntheticPoolUnits, hoistPoolUnits, typeDescPoolUnits, bucketCount
@docs opSymbol, sortOps
@docs Census, emptyCensus, addUnitCensus, renderSizes

-}

import Array exposing (Array)
import Compiler.Core.StableHash as StableHash
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.StableNames as StableNames
import Dict exposing (Dict)
import Mlir.Mlir exposing (MlirAttr(..), MlirOp)
import Set



-- ====== UNIT IDS ======


{-| A unit: its kind (0 a module's bucket, 1 the synthetic pool, 2 the hoist
pool, 3 the shared declarations or the type descriptor pool, 4 the link unit), its name (the home module as
`<author>/<project>:<Module>` for kind 0) and its bucket. Units are emitted in
the order of this tuple.
-}
type alias UnitId =
    ( Int, String, Int )


{-| The unit that holds the kernel declarations and type descriptors when the
output is one module (without `Config.bundleOn`).
-}
sharedUnit : UnitId
sharedUnit =
    ( 3, "shared", 0 )


{-| The unit that holds the entry function and the port registration
function, emitted last.
-}
linkUnit : UnitId
linkUnit =
    ( 4, "link", 0 )


{-| The unit of the descriptor pool that holds the type descriptor `symbol`
(`__eco_type_<A>_<B>`): bucket `StableHash(symbol) mod typeDescPoolUnits`.
-}
typeDescUnit : String -> UnitId
typeDescUnit symbol =
    ( 3, "typedesc", modBy typeDescPoolUnits (symbolHash symbol) )


{-| The unit's name as the units dump writes it: `<home>#<bucket>`,
`synthetic#<bucket>`, `hoisted#<bucket>`, `typedesc#<bucket>`, `shared` or
`link`.
-}
unitLabel : UnitId -> String
unitLabel ( kind, name, bucket ) =
    if kind >= 3 && name /= "typedesc" then
        name

    else
        name ++ "#" ++ String.fromInt bucket



-- ====== THE RULE ======


{-| The target number of specs per bucket of a home module (D7). -}
bucketSpecs : Int
bucketSpecs =
    256


{-| The number of units of the synthetic pool, a constant of the output format. -}
syntheticPoolUnits : Int
syntheticPoolUnits =
    2


{-| The number of units of the type descriptor pool, a constant of the output
format.
-}
typeDescPoolUnits : Int
typeDescPoolUnits =
    32


{-| The number of units of the hoist pool, a constant of the output format. -}
hoistPoolUnits : Int
hoistPoolUnits =
    4


{-| The bucket count of a home module with `n` specs: the least power of two
`k` with `k * bucketSpecs >= n`, and 1 for an empty module.
-}
bucketCount : Int -> Int
bucketCount n =
    let
        go k =
            if k * bucketSpecs >= n then
                k

            else
                go (k * 2)
    in
    go 1


{-| The stable hash of a symbol, the same on every host (`StableHash`). -}
symbolHash : String -> Int
symbolHash sym =
    StableHash.finish (StableHash.string sym StableHash.init)


{-| Where a spec's home puts it before its bucket is known. -}
type Home
    = ModuleHome String
    | SyntheticHome
    | HoistHome


homeOf : Mono.SpecializationRegistry -> Int -> Home
homeOf registry specId =
    case Array.get specId registry.reverseMapping of
        Just (Just ( Mono.Global (ModuleName.Canonical pkg moduleName) _, _ )) ->
            if pkg == ( "eco", "hoisted" ) then
                HoistHome

            else if pkg == Pkg.kernel then
                SyntheticHome

            else
                ModuleHome (Pkg.toChars pkg ++ ":" ++ moduleName)

        _ ->
            SyntheticHome


{-| The owner of a CAF split off a define: `X_$_H` for `X_caf_$_H`, when the
symbol has that form.
-}
cafOwner : String -> Maybe String
cafOwner sym =
    case List.reverse (String.indexes "_caf_$_" sym) of
        i :: _ ->
            Just (String.left i sym ++ String.dropLeft (i + 4) sym)

        [] ->
            Nothing



-- ====== THE PLAN ======


{-| The units of a program in emission order, each with its specs (SpecId and
node) sorted by symbol; `unitOf`, every spec symbol's unit; and `buckets`, the
bucket count of every home module.
-}
type alias Plan =
    { units : List ( UnitId, List ( Int, Mono.MonoNode ) )
    , unitOf : Dict String UnitId
    , buckets : Dict String Int
    }


{-| The unit of a spec symbol in `p`, or the synthetic pool's unit by its
hash for a symbol the plan does not know.
-}
unitOfSymbol : Plan -> String -> UnitId
unitOfSymbol p sym =
    case Dict.get sym p.unitOf of
        Just u ->
            u

        Nothing ->
            ( 1, "synthetic", modBy syntheticPoolUnits (symbolHash sym) )


{-| Assigns every spec with a node to its unit, as the module documentation
describes, and returns the plan.
-}
plan : Mono.SpecializationRegistry -> Array (Maybe Mono.MonoNode) -> Plan
plan registry nodes =
    let
        specs : List ( Int, String, Mono.MonoNode )
        specs =
            Array.foldr
                (\maybeNode ( i, acc ) ->
                    case maybeNode of
                        Just node ->
                            ( i - 1, ( i, StableNames.symbolOf registry i, node ) :: acc )

                        Nothing ->
                            ( i - 1, acc )
                )
                ( Array.length nodes - 1, [] )
                nodes
                |> Tuple.second

        symbols =
            List.foldl (\( _, sym, _ ) acc -> Set.insert sym acc) Set.empty specs

        attachedTo sym =
            case cafOwner sym of
                Just owner ->
                    if Set.member owner symbols then
                        Just owner

                    else
                        Nothing

                Nothing ->
                    Nothing

        counts : Dict String Int
        counts =
            List.foldl
                (\( i, sym, _ ) acc ->
                    case ( attachedTo sym, homeOf registry i ) of
                        ( Nothing, ModuleHome m ) ->
                            Dict.update m (\c -> Just (1 + Maybe.withDefault 0 c)) acc

                        _ ->
                            acc
                )
                Dict.empty
                specs

        buckets =
            Dict.map (\_ n -> bucketCount n) counts

        ownUnit i sym =
            case homeOf registry i of
                ModuleHome m ->
                    ( 0, m, modBy (Maybe.withDefault 1 (Dict.get m buckets)) (symbolHash sym) )

                SyntheticHome ->
                    ( 1, "synthetic", modBy syntheticPoolUnits (symbolHash sym) )

                HoistHome ->
                    ( 2, "hoisted", modBy hoistPoolUnits (symbolHash sym) )

        primary : Dict String UnitId
        primary =
            List.foldl
                (\( i, sym, _ ) acc ->
                    case attachedTo sym of
                        Nothing ->
                            Dict.insert sym (ownUnit i sym) acc

                        Just _ ->
                            acc
                )
                Dict.empty
                specs

        unitOf =
            List.foldl
                (\( i, sym, _ ) acc ->
                    case attachedTo sym |> Maybe.andThen (\o -> Dict.get o primary) of
                        Just u ->
                            Dict.insert sym u acc

                        Nothing ->
                            if Dict.member sym acc then
                                acc

                            else
                                Dict.insert sym (ownUnit i sym) acc
                )
                primary
                specs

        grouped : Dict UnitId (List ( String, Int, Mono.MonoNode ))
        grouped =
            List.foldl
                (\( i, sym, node ) acc ->
                    let
                        u =
                            Maybe.withDefault (ownUnit i sym) (Dict.get sym unitOf)
                    in
                    Dict.update u (\l -> Just (( sym, i, node ) :: Maybe.withDefault [] l)) acc
                )
                Dict.empty
                specs
    in
    { units =
        Dict.toList grouped
            |> List.map
                (\( u, members ) ->
                    ( u
                    , members
                        |> List.sortBy (\( sym, i, _ ) -> ( sym, i ))
                        |> List.map (\( _, i, node ) -> ( i, node ))
                    )
                )
    , unitOf = unitOf
    , buckets = buckets
    }



-- ====== OPS ======


{-| The `sym_name` of a top-level op, or `""`. -}
opSymbol : MlirOp -> String
opSymbol op =
    case Dict.get "sym_name" op.attrs of
        Just (StringAttr name) ->
            name

        _ ->
            ""


{-| Sorts a unit's top-level ops by symbol. Two ops never share a symbol
(NAME\_001); an op without one sorts first, in its original order.
-}
sortOps : List MlirOp -> List MlirOp
sortOps ops =
    List.sortBy opSymbol ops



-- ====== SIZES ======


{-| What the `UNITS` line of `--stats` reports: the units with ops, and the
number of specs and of top-level ops of each, and the lambdas a unit generated
whose owner is in another unit (`foreignLambdas`), and those a unit queued
that an earlier unit had already generated (`requeuedLambdas`).
-}
type alias Census =
    { specSizes : List Int
    , opSizes : List Int
    , foreignLambdas : Int
    , requeuedLambdas : Int
    }


{-| A census with no unit. -}
emptyCensus : Census
emptyCensus =
    { specSizes = [], opSizes = [], foreignLambdas = 0, requeuedLambdas = 0 }


{-| Adds one unit's counts to a census. -}
addUnitCensus : { specs : Int, ops : Int, foreign : Int, requeued : Int } -> Census -> Census
addUnitCensus u c =
    { specSizes = u.specs :: c.specSizes
    , opSizes = u.ops :: c.opSizes
    , foreignLambdas = c.foreignLambdas + u.foreign
    , requeuedLambdas = c.requeuedLambdas + u.requeued
    }


{-| The census as `key=value` pairs: unit count and spec count, then the
median, p90, p99 and maximum of specs and of ops per unit (spec units only;
the shared and link units are not counted), and the lambda counts.
-}
renderSizes : Census -> String
renderSizes c =
    let
        stats name xs =
            let
                sorted =
                    List.sort xs |> Array.fromList

                n =
                    Array.length sorted

                at q =
                    if n == 0 then
                        0

                    else
                        Maybe.withDefault 0 (Array.get (min (n - 1) ((q * n) // 100)) sorted)
            in
            " " ++ name ++ "=" ++ String.join "/" (List.map String.fromInt [ at 50, at 90, at 99, at 100 ])
    in
    "units="
        ++ String.fromInt (List.length c.specSizes)
        ++ " specs="
        ++ String.fromInt (List.sum c.specSizes)
        ++ stats "specsMedP90P99Max" c.specSizes
        ++ stats "opsMedP90P99Max" c.opSizes
        ++ " foreignLambdas="
        ++ String.fromInt c.foreignLambdas
        ++ " requeuedLambdas="
        ++ String.fromInt c.requeuedLambdas
