module Compiler.GenerateMlir.Units exposing
    ( UnitId, unitLabel, sharedUnit, linkUnit, typeDescUnit
    , Plan, plan, unitOfSymbol
    , bucketSpecs, syntheticPoolUnits, typeDescPoolUnits, bucketCount
    , opSymbol, sortOps
    , Census, emptyCensus, addUnitCensus, renderSizes
    )

{-| The code generated for a part of the program can be reused in a later build
only if a change elsewhere leaves that part's contents alone. This module divides
the program's MLIR into such parts, the _output units_, and says which unit each
piece belongs to.

A unit is a group of top-level ops that are emitted together. The unit of a
specialization (a _spec_) follows from its home module, its symbol
(`StableNames.symbolOf`) and the specs its module has:

  - A spec of a module goes to one of that module's _buckets_, unless a rule below
    says otherwise. `bucketCount` gives the number of buckets, `k`, from the number
    of the module's specs, and the spec's bucket is the hash of its symbol modulo
    `k`. The module is that of the spec's global, or the one of a function that the
    spec is made for, where `registry.unitModules` has one. When `k` doubles, bucket `b` divides into the new buckets `b` and `b + k`.
  - A record accessor, or a spec of a module of `elm/kernel`, goes to the
    _synthetic pool_, a fixed number of units, by the hash of its symbol.
  - A constant hoisted by `Compiler.MonoOpt.CafHoist` goes to a bucket of the module
    whose code it was in, but is not counted among the module's specs.
  - Global optimization can move the expression of a definition `X_$_H` into a new
    one without arguments, `X_caf_$_H` (`StableNames.insertCafTag`). If the program
    has the old spec too, the new one goes to its unit and is not counted among the
    module's specs.

The ops generated for a spec go to the spec's unit, and so do the functions of the
lambdas its code queues, unless an earlier unit has them already and units are not
fragments of their own.

Some ops belong to no one spec. With units that are fragments of their own
(`Config.bundleOn`), a unit has a copy of each kernel declaration it uses, and the
type descriptors are in a pool of their own (`typeDescUnit`). Otherwise the kernel
declarations and the type information are in the `sharedUnit`. The entry function
and the port registration function are in the `linkUnit`.

Units are ordered by `UnitId`, which puts the link unit last.

@docs UnitId, unitLabel, sharedUnit, linkUnit, typeDescUnit
@docs Plan, plan, unitOfSymbol
@docs bucketSpecs, syntheticPoolUnits, typeDescPoolUnits, bucketCount
@docs opSymbol, sortOps
@docs Census, emptyCensus, addUnitCensus, renderSizes

-}

import Array exposing (Array)
import Compiler.Core.StableHash as StableHash
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.MonoOpt.CafHoist as CafHoist
import Dict exposing (Dict)
import Mlir.Mlir exposing (MlirAttr(..), MlirOp)
import Set



-- ====== UNIT IDS ======


{-| The identity of a unit: its kind, its name and its bucket. Units are emitted in
the order of this tuple.

The kind is 0 for a module's bucket, 1 for the synthetic pool, 3 for the shared
unit or the type descriptor pool, and 4 for the link unit. No unit has 2.
The name of a module's bucket is the module, as `<author>/<project>:<Module>`.

-}
type alias UnitId =
    ( Int, String, Int )


{-| The unit that holds the kernel declarations and the type information of the
whole program when units are not fragments of their own (`Config.bundleOn`).
-}
sharedUnit : UnitId
sharedUnit =
    ( 3, "shared", 0 )


{-| The unit that holds the entry function and the port registration function. It
comes after the others.
-}
linkUnit : UnitId
linkUnit =
    ( 4, "link", 0 )


{-| Returns the unit of the type descriptor pool that holds the descriptor named
`symbol`, chosen by the hash of the symbol.
-}
typeDescUnit : String -> UnitId
typeDescUnit symbol =
    ( 3, "typedesc", modBy typeDescPoolUnits (symbolHash symbol) )


{-| Returns the unit's name as text: `<home>#<bucket>`, `synthetic#<bucket>`,
`typedesc#<bucket>`, `shared` or `link`.
-}
unitLabel : UnitId -> String
unitLabel ( kind, name, bucket ) =
    if kind >= 3 && name /= "typedesc" then
        name

    else
        name ++ "#" ++ String.fromInt bucket



-- ====== THE RULE ======


{-| The largest average number of specs in the buckets of a module, by the count
that `bucketCount` is given. One bucket can hold more.
-}
bucketSpecs : Int
bucketSpecs =
    256


{-| The number of units of the synthetic pool. Changing it moves specs between
units.
-}
syntheticPoolUnits : Int
syntheticPoolUnits =
    2


{-| The number of units of the type descriptor pool. Changing it moves descriptors
between units.
-}
typeDescPoolUnits : Int
typeDescPoolUnits =
    32


{-| Returns the number of buckets of a module with `n` specs: the least power of
two `k`, from 1 up, with `k * bucketSpecs >= n`.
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


{-| Returns the hash of a symbol, made with `StableHash` so that it is the same on
whatever host the compiler runs.
-}
symbolHash : String -> Int
symbolHash sym =
    StableHash.finish (StableHash.string sym StableHash.init)


{-| The group of units a spec belongs to, before its bucket is known.

`ModuleHome` is the buckets of a module, and carries the name they have in a
`UnitId`.

`SyntheticHome` is the synthetic pool.

-}
type Home
    = ModuleHome String
    | SyntheticHome


{-| Returns the group of units that the spec `specId` belongs to: the buckets of its
module (`CafHoist.homeOf`), or the synthetic pool if that is one of `elm/kernel`.
-}
homeOf : Mono.SpecializationRegistry -> Int -> Home
homeOf registry specId =
    case CafHoist.homeOf registry specId of
        ModuleName.Canonical pkg moduleName ->
            if pkg == Pkg.kernel then
                SyntheticHome

            else
                ModuleHome (Pkg.toChars pkg ++ ":" ++ moduleName)


{-| Tells whether a spec is a constant that `Compiler.MonoOpt.CafHoist` moved out of
the code of its module.
-}
isHoist : Mono.SpecializationRegistry -> Int -> Bool
isHoist registry specId =
    case Array.get specId registry.reverseMapping of
        Just (Just ( Mono.Global _ name, _ )) ->
            String.startsWith CafHoist.hoistPrefix name

        _ ->
            False


{-| Returns the symbol of the definition whose expression became the definition
`sym`: `X_$_H` for `X_caf_$_H`, and `Nothing` for a symbol without `_caf_$_`. Only
the text is looked at, so the program need not have a spec of that name.
-}
cafOwner : String -> Maybe String
cafOwner sym =
    case List.reverse (String.indexes "_caf_$_" sym) of
        i :: _ ->
            Just (String.left i sym ++ String.dropLeft (i + 4) sym)

        [] ->
            Nothing



-- ====== THE PLAN ======


{-| The division of a program's specs into units.

`units` holds the units that have specs, in emission order, each with the SpecIds
of its specs in the order of their symbols. `unitOf` gives the unit of
a spec by its symbol. `buckets` gives the number of buckets of a module by its name
in a `UnitId`.

-}
type alias Plan =
    { units : List ( UnitId, List Int )
    , unitOf : Dict String UnitId
    , buckets : Dict String Int
    }


{-| Returns the unit of the spec with the symbol `sym`. For a symbol the plan does
not know it is a unit of the synthetic pool, by the symbol's hash.
-}
unitOfSymbol : Plan -> String -> UnitId
unitOfSymbol p sym =
    case Dict.get sym p.unitOf of
        Just u ->
            u

        Nothing ->
            ( 1, "synthetic", modBy syntheticPoolUnits (symbolHash sym) )


{-| Returns the plan that gives each spec that has an entry in `present` its unit, by the
rules in the module docstring. What the entry is does not matter.
-}
plan : Mono.SpecializationRegistry -> Array (Maybe a) -> Plan
plan registry present =
    let
        specs : List ( Int, String )
        specs =
            Array.foldr
                (\entry ( i, acc ) ->
                    case entry of
                        Just _ ->
                            ( i - 1, ( i, StableNames.symbolOf registry i ) :: acc )

                        Nothing ->
                            ( i - 1, acc )
                )
                ( Array.length present - 1, [] )
                present
                |> Tuple.second

        symbols =
            List.foldl (\( _, sym ) acc -> Set.insert sym acc) Set.empty specs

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
                (\( i, sym ) acc ->
                    case ( attachedTo sym, homeOf registry i ) of
                        ( Nothing, ModuleHome m ) ->
                            if isHoist registry i then
                                acc

                            else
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

        primary : Dict String UnitId
        primary =
            List.foldl
                (\( i, sym ) acc ->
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
                (\( i, sym ) acc ->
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

        grouped : Dict UnitId (List ( String, Int ))
        grouped =
            List.foldl
                (\( i, sym ) acc ->
                    let
                        u =
                            Maybe.withDefault (ownUnit i sym) (Dict.get sym unitOf)
                    in
                    Dict.update u (\l -> Just (( sym, i ) :: Maybe.withDefault [] l)) acc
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
                        |> List.sort
                        |> List.map Tuple.second
                    )
                )
    , unitOf = unitOf
    , buckets = buckets
    }



-- ====== OPS ======


{-| Returns the `sym_name` of an op, or `""` if it has none.
-}
opSymbol : MlirOp -> String
opSymbol op =
    case Dict.get "sym_name" op.attrs of
        Just (StringAttr name) ->
            name

        _ ->
            ""


{-| Returns a unit's ops in the order of their symbols, those without a symbol
first.
-}
sortOps : List MlirOp -> List MlirOp
sortOps ops =
    List.sortBy opSymbol ops



-- ====== SIZES ======


{-| The sizes of the units added so far, for the `UNITS` line of `--stats`.

`specSizes` and `opSizes` hold the number of specs and of top-level ops of each
unit, newest first. `foreignLambdas` counts the lambdas in a unit other than that
of the spec they belong to, and `requeuedLambdas` those a unit queued that an
earlier unit has too.

-}
type alias Census =
    { specSizes : List Int
    , opSizes : List Int
    , foreignLambdas : Int
    , requeuedLambdas : Int
    }


{-| A census of no units.
-}
emptyCensus : Census
emptyCensus =
    { specSizes = [], opSizes = [], foreignLambdas = 0, requeuedLambdas = 0 }


{-| Returns the census with the counts of one more unit.
-}
addUnitCensus : { specs : Int, ops : Int, foreign : Int, requeued : Int } -> Census -> Census
addUnitCensus u c =
    { specSizes = u.specs :: c.specSizes
    , opSizes = u.ops :: c.opSizes
    , foreignLambdas = c.foreignLambdas + u.foreign
    , requeuedLambdas = c.requeuedLambdas + u.requeued
    }


{-| Renders a census as `key=value` pairs on one line: the number of units and of
specs; the median, the 90th and 99th percentiles and the maximum of the specs per
unit, and of the ops per unit; and the two counts of lambdas.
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
