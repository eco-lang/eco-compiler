module Compiler.GenerateMlir.NamesDump exposing
    ( graphRows, trailerRows, localRows, typeRows, render
    , globalName
    )

{-| A small edit to a program should leave the names of unrelated emitted code
alone, and a list of those names from each of two builds shows whether it did.
This module makes that list, the _names dump_, from the names that the front end
makes up for specializations, closures, local functions and types. The setting
`names.dump` asks for it.

The line for a name reads `kind key owner name`, with a further column on some
lines. The columns are separated by tabs and the lines are sorted. The kinds, and
what `key` and `owner` are for each:

  - `spec`: a specialization with a stable symbol, when that symbol has none of the
    forms below. The key is the part of the symbol after its last `_$_`, and the
    owner is its global (`globalName`). The further column, `shape=<S> in=<names>`,
    is there when monomorphization supplied it
    (`Compiler.Monomorphize.Solver.MemberNames.dumpRows`).
  - `caf`: a CAF that global optimization split off a define. The key is as for
    `spec`, and the owner is the define's symbol.
  - `hoist`: a CAF hoisted out of specializations and named by its owner,
    `<owner>_hoist_<k>`. The key is `k` and the owner the owning specialization's
    symbol. A hoisted CAF named by its content has a `spec` line instead.
  - `legacy`: a specialization without a stable symbol. The key is its SpecId and
    the owner its global.
  - `lambda`: a closure, `<owner>_lambda_<key>` (`StableNames.lambdaSymbols`), where
    `<owner>` is the symbol of the specialization that holds it.
  - `tail` and `lazy`, with `names.stable` on: a local tail-recursive function,
    `_tail_<disp>$<k>$<owner>`, and a `VirtualDom.lazy` thunk,
    `_lazy<n>$<k>$<owner>`. The key is `<disp>$<k>` or `<n>$<k>`, and the owner the
    enclosing function's symbol.
  - `typekey`: a type registered for the runtime. The key is its stable key
    (`StableNames.typeKey`), the owner `-`, and the name what the output calls the
    type: its descriptor symbol with type descriptors on, and its TypeId otherwise.
  - `srclambda`: a lambda of the source. The key and the name are the name that
    monomorphization gives it inside the keys it hashes, which is not an emitted
    name, and the owner is the global that holds it.

Whether a stable symbol gets a `spec`, a `caf` or a `hoist` line is read off its
spelling. A value whose own name ends in `_caf` can therefore get a `caf` line.

@docs graphRows, trailerRows, localRows, typeRows, render
@docs globalName

-}

import Array
import Compiler.Elm.ModuleName as ModuleName
import Compiler.GenerateMlir.Context as Ctx
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.StableNames as StableNames
import Dict exposing (Dict)
import Mlir.Mlir exposing (MlirAttr(..), MlirOp)
import Set


{-| Returns a global's name as the dump writes it: `<author>/<project>/<Module>.<name>`,
or `accessor:<field>` for a record accessor.
-}
globalName : Mono.Global -> String
globalName global =
    case global of
        Mono.Global (ModuleName.Canonical ( author, project ) moduleName) name ->
            author ++ "/" ++ project ++ "/" ++ moduleName ++ "." ++ name

        Mono.Accessor field ->
            "accessor:" ++ field


{-| Joins the columns of one line with tabs.
-}
row : List String -> String
row =
    String.join "\t"


{-| Returns the rows of the specializations and closures of the final graph: one
per specialization with a node (`spec`, `caf`, `hoist` or `legacy`) and one per
symbol that `StableNames.lambdaSymbols` gives a closure. That includes the closure
that is a definition's whole body, which is emitted under the specialization's own
symbol.
-}
graphRows : Mono.MonoGraph -> List String
graphRows (Mono.MonoGraph { nodes, registry }) =
    let
        specRow i =
            let
                sym =
                    StableNames.symbolOf registry i

                owner =
                    case Registry.globalAt i registry of
                        Just g ->
                            globalName g

                        Nothing ->
                            "?"

                stable =
                    case Array.get i registry.symbols of
                        Just s ->
                            not (String.isEmpty s)

                        Nothing ->
                            False
            in
            if not stable then
                row [ "legacy", String.fromInt i, owner, sym ]

            else
                case splitLast "_hoist_" sym of
                    Just ( ownerSym, k ) ->
                        if String.all Char.isDigit k && not (String.contains "_$_" k) then
                            row [ "hoist", k, ownerSym, sym ]

                        else
                            plainSpec sym owner

                    Nothing ->
                        if String.contains "_caf_$_" sym then
                            row [ "caf", suffix sym, String.replace "_caf_$_" "_$_" sym, sym ]

                        else
                            plainSpec sym owner

        plainSpec sym owner =
            row [ "spec", suffix sym, owner, sym ]

        specRows =
            Array.foldl
                (\maybeNode ( i, acc ) ->
                    case maybeNode of
                        Just _ ->
                            ( i + 1, specRow i :: acc )

                        Nothing ->
                            ( i + 1, acc )
                )
                ( 0, [] )
                nodes
                |> Tuple.second

        lambdaRows =
            (StableNames.lambdaSymbols registry nodes).symbols
                |> Dict.values
                |> Set.fromList
                |> Set.toList
                |> List.map
                    (\sym ->
                        case splitLast "_lambda_" sym of
                            Just ( owner, key ) ->
                                row [ "lambda", key, owner, sym ]

                            Nothing ->
                                row [ "lambda", "?", "?", sym ]
                    )
    in
    specRows ++ lambdaRows


{-| Returns the rows that are known only once code is generated: the `localRows` of
`lambdaSymbols`, the symbols of the functions generated for lambdas, and the
`typeRows` of `ctx`.
-}
trailerRows : Ctx.Context -> List String -> List String
trailerRows ctx lambdaSymbols =
    localRows lambdaSymbols ++ typeRows ctx


{-| Returns the `tail` and `lazy` rows made from `lambdaSymbols` by their spelling.
A `$cap` at the end of a symbol is dropped first.
-}
localRows : List String -> List String
localRows lambdaSymbols =
    lambdaSymbols
        |> List.filterMap (\name -> localRow (dropSuffix "$cap" name))


{-| Returns the rows of the types registered in `ctx`, one per type.
-}
typeRows : Ctx.Context -> List String
typeRows ctx =
    let
        typeName mt id =
            if Ctx.typeDescsOn ctx then
                StableNames.typeDescSymbol (StableNames.typeKeyPair mt)

            else
                String.fromInt id
    in
    Mono.layoutMapFoldl
        (\mt id acc -> row [ "typekey", String.fromInt (StableNames.typeKey mt), "-", typeName mt id ] :: acc)
        []
        ctx.typeRegistry.typeIds


{-| Returns the row of a local function's symbol, `_tail_<disp>$<k>$<enclosing>` or
`_lazy<n>$<k>$<enclosing>`. Returns `Nothing` for a symbol that begins with neither
`_tail_` nor `_lazy`.
-}
localRow : String -> Maybe String
localRow name =
    let
        parts prefix kind =
            case String.split "$" (String.dropLeft (String.length prefix) name) of
                first :: k :: rest ->
                    Just (row [ kind, first ++ "$" ++ k, String.join "$" rest, name ])

                _ ->
                    Nothing
    in
    if String.startsWith "_tail_" name then
        parts "_tail_" "tail"

    else if String.startsWith "_lazy" name then
        parts "_lazy" "lazy"

    else
        Nothing


{-| Returns the dump's text: the rows of `monoRows` and `rows`, sorted, with
duplicates dropped, one per line.

A row of `monoRows` that begins with `@spec` is not a line of its own. It holds a
symbol and an extra column, which is appended to the `spec` row of that symbol in
`rows`, if there is one.

-}
render : List String -> List String -> String
render monoRows rows =
    let
        ( extras, plain ) =
            List.foldl
                (\r ( ex, pl ) ->
                    case String.split "\t" r of
                        [ "@spec", sym, extra ] ->
                            ( Dict.insert sym extra ex, pl )

                        _ ->
                            ( ex, r :: pl )
                )
                ( Dict.empty, [] )
                monoRows

        withExtra r =
            case String.split "\t" r of
                [ "spec", _, _, sym ] ->
                    case Dict.get sym extras of
                        Just extra ->
                            r ++ "\t" ++ extra

                        Nothing ->
                            r

                _ ->
                    r
    in
    (plain ++ List.map withExtra rows)
        |> Set.fromList
        |> Set.toList
        |> List.map (\r -> r ++ "\n")
        |> String.concat


{-| Returns the part of a symbol after its last `_$_`, or `-` when it has none.
-}
suffix : String -> String
suffix sym =
    case splitLast "_$_" sym of
        Just ( _, s ) ->
            s

        Nothing ->
            "-"


{-| Splits `s` at the last occurrence of `sep`, which is in neither part. Returns
`Nothing` when `sep` does not occur.
-}
splitLast : String -> String -> Maybe ( String, String )
splitLast sep s =
    case List.reverse (String.indexes sep s) of
        i :: _ ->
            Just ( String.left i s, String.dropLeft (i + String.length sep) s )

        [] ->
            Nothing


{-| Returns `s` without `sfx` at its end, or `s` itself when it does not end so.
-}
dropSuffix : String -> String -> String
dropSuffix sfx s =
    if String.endsWith sfx s then
        String.dropRight (String.length sfx) s

    else
        s
