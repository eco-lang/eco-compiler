module Compiler.MonoOpt.ListTemplateRun exposing (tablesOf, report)

{-| Makes the tables that the templates of the `List` functions are decided from (`Compiler.MonoOpt.ListTemplate`) for
a whole program, and counts the templates for a report.

@docs tablesOf, report

-}

import Array exposing (Array)
import Compiler.Config as Config
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.Registry as Registry
import Compiler.MonoOpt.ListTemplate as ListTemplate
import Dict


{-| Returns the tables of a graph, of which `loaded` is loaded. `rows` are the rows of its nodes, by SpecId.
-}
tablesOf : Reads.Loaded -> Mono.MonoGraph -> Array (Maybe ListTemplate.Row) -> ListTemplate.Tables
tablesOf loaded (Mono.MonoGraph g) rows =
    { globals = Reads.fromRegistry g.registry "global" (Registry.globals g.registry)
    , stamps = Reads.fromSome loaded "callback stamp" (\specId -> Dict.get specId g.listCallbacks)
    , rows = Reads.fromAll loaded "list template" rows
    }


{-| Returns a line with the number of templates of a graph: for each op that has some, `name=n/direct`, where `n`
is their number and `direct` how many of them have a known callback.
-}
report : Config.EcoConfig -> Mono.MonoGraph -> String
report cfg ((Mono.MonoGraph g) as graph) =
    let
        counts =
            ListTemplate.templates (tablesOf (Reads.loadedOf graph) graph (Array.map (Maybe.andThen (ListTemplate.rowOf cfg)) g.nodes))
                |> Reads.wholeRows
                |> List.foldl
                    (\( _, info ) ->
                        Dict.update (ListTemplate.opName info.op)
                            (\c ->
                                let
                                    ( n, d ) =
                                        Maybe.withDefault ( 0, 0 ) c
                                in
                                Just
                                    ( n + 1
                                    , if info.callee == Nothing then
                                        d

                                      else
                                        d + 1
                                    )
                            )
                    )
                    Dict.empty
    in
    "[list-template] "
        ++ String.join " "
            (List.map (\( k, ( n, direct ) ) -> k ++ "=" ++ String.fromInt n ++ "/" ++ String.fromInt direct)
                (Dict.toList counts)
            )
