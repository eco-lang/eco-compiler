module Compiler.GenerateMlir.UnitsRun exposing (plan, partOf, isCounted, homeOfUnit, isHoist)

{-| Divides the specializations of a program into output units, by the rules in
`Compiler.GenerateMlir.Units`. The division depends on the whole program: on how many
specializations each module has, and on whether the definition that another one was split
off is still there.

@docs plan, partOf, isCounted, homeOfUnit, isHoist

-}

import Array exposing (Array)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.GenerateMlir.Units as Units exposing (Plan, UnitId)
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.MonoOpt.CafHoistRun as CafHoistRun
import Dict exposing (Dict)
import Set


{-| The group of units a spec belongs to, before its bucket is known.

`ModuleHome` is the buckets of a module, and carries the name they have in a
`UnitId`.

`SyntheticHome` is the synthetic pool.

-}
type Home
    = ModuleHome String
    | SyntheticHome


{-| Returns the group of units that the spec `specId` belongs to: the buckets of its
module (`CafHoistRun.homeOf`), or the synthetic pool if that is one of `elm/kernel`.
-}
homeOf : Mono.SpecializationRegistry -> Int -> Home
homeOf registry specId =
    case CafHoistRun.homeOf registry specId of
        ModuleName.Canonical pkg moduleName ->
            if pkg == Pkg.kernel then
                SyntheticHome

            else
                ModuleHome (homeOfUnit (ModuleName.Canonical pkg moduleName))


{-| Tells whether a spec is a constant that `Compiler.MonoOpt.CafHoist` moved out of
the code of its module.
-}
isHoist : Mono.SpecializationRegistry -> Int -> Bool
isHoist registry specId =
    case Registry.globalAt specId registry of
        Just (Mono.Global _ name) ->
            String.startsWith CafHoistRun.hoistPrefix name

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


{-| Returns the plan that gives each spec that has an entry in `present` its unit, by the
rules of `Compiler.GenerateMlir.Units`. What the entry is does not matter.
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
            Dict.map (\_ n -> Units.bucketCount n) counts

        ownUnit i sym =
            case homeOf registry i of
                ModuleHome m ->
                    ( 0, m, modBy (Maybe.withDefault 1 (Dict.get m buckets)) (Units.symbolHash sym) )

                SyntheticHome ->
                    ( 1, "synthetic", modBy Units.syntheticPoolUnits (Units.symbolHash sym) )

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


{-| Returns the unit that a specialization belongs to by a plan, also when the final program does not have it. It then has the
unit that it would have if it were added without a change of the number of buckets.
-}
partOf : Mono.SpecializationRegistry -> Plan -> Int -> UnitId
partOf registry made specId =
    let
        sym : String
        sym =
            StableNames.symbolOf registry specId

        own : UnitId
        own =
            case homeOf registry specId of
                ModuleHome m ->
                    ( 0, m, modBy (Maybe.withDefault 1 (Dict.get m made.buckets)) (Units.symbolHash sym) )

                SyntheticHome ->
                    ( 1, "synthetic", modBy Units.syntheticPoolUnits (Units.symbolHash sym) )
    in
    case Dict.get sym made.unitOf of
        Just unit ->
            unit

        Nothing ->
            cafOwner sym
                |> Maybe.andThen (\owner -> Dict.get owner made.unitOf)
                |> Maybe.withDefault own


{-| Tells whether a specialization of the final program is one of those that the number of units of its module is made from, given the plan.
-}
isCounted : Mono.SpecializationRegistry -> Plan -> Int -> Bool
isCounted registry made specId =
    let
        attached : Bool
        attached =
            case cafOwner (StableNames.symbolOf registry specId) of
                Just owner ->
                    Dict.member owner made.unitOf

                Nothing ->
                    False
    in
    homeOf registry specId /= SyntheticHome && not (isHoist registry specId) && not attached


{-| Returns the name that a unit has for a module.
-}
homeOfUnit : ModuleName.Canonical -> String
homeOfUnit (ModuleName.Canonical pkg moduleName) =
    Pkg.toChars pkg ++ ":" ++ moduleName
