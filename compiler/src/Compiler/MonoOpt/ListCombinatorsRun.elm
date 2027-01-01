module Compiler.MonoOpt.ListCombinatorsRun exposing (recognize, report)

{-| Finds the elm/core `List` functions (`Compiler.MonoOpt.ListCombinators`) among all specializations of a program.

@docs recognize, report

-}

import Array
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Compiler.MonoOpt.ListCombinators as ListCombinators
import Dict exposing (Dict)


{-| Returns, keyed by SpecId, the combinator of every specialization that is one (`ListCombinators.ofGlobal`). A
specialization that the program does not have is left out.
-}
recognize : Mono.SpecializationRegistry -> Dict Int ListCombinators.Combinator
recognize registry =
    Array.toIndexedList (Registry.globals registry)
        |> List.foldl
            (\( specId, entry ) acc ->
                case entry |> Maybe.andThen ListCombinators.ofGlobal of
                    Just comb ->
                        Dict.insert specId comb acc

                    Nothing ->
                        acc
            )
            Dict.empty


{-| Returns a one-line census of the recognized specializations in `graph`.

The line starts `[list-combinators] total=N`, where N is the number recognized,
followed by `name=count` for each combinator with at least one spec, largest
count first and ties in alphabetical order.

-}
report : Mono.MonoGraph -> String
report (Mono.MonoGraph graph) =
    let
        counts : Dict String Int
        counts =
            recognize graph.registry
                |> Dict.foldl
                    (\_ comb acc ->
                        let
                            key =
                                ListCombinators.combinatorName comb
                        in
                        Dict.insert key (1 + Maybe.withDefault 0 (Dict.get key acc)) acc
                    )
                    Dict.empty

        total =
            Dict.foldl (\_ n acc -> n + acc) 0 counts

        rendered =
            Dict.toList counts
                |> List.sortBy (\( _, n ) -> negate n)
                |> List.map (\( k, n ) -> k ++ "=" ++ String.fromInt n)
                |> String.join " "
    in
    "[list-combinators] total=" ++ String.fromInt total ++ " " ++ rendered
