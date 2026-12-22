module Compiler.GenerateMlir.NamesDump exposing
    ( graphRows, trailerRows, localRows, typeRows, render
    , globalName
    )

{-| The names dump (`names.dump`): one tab-separated line per name the front
end mints for an emitted entity, `kind key owner name [extra]`, sorted, so that
two builds can be compared name by name (the locality gate of
plans/incremental-front-end-01-stable-names.md, step N8:
`design_docs/incremental-builds/experiments/names-locality/`).

The kinds, and what `key` and `owner` are for each:

  - `spec`: a specialization named by `StableNames.specSymbol`; the key is its
    hash (the symbol's suffix after `_$_`), the owner its global
    (`<author>/<project>/<Module>.<name>`, or `accessor:<field>`). With the
    solver engine the extra column is `shape=<S> in=<tokens>`
    (`Compiler.Monomorphize.Solver.MemberNames.dumpRows`).
  - `caf`: a CAF global optimization split off a define; the owner is the
    define's symbol.
  - `hoist`: a CAF hoisted out of specs; the key is its ordinal among its
    owner's hoists, the owner the owning spec's symbol.
  - `legacy`: a spec with no stable symbol (expected never with `names.stable`
    on); the key is its SpecId.
  - `lambda`: a closure, `<owner>_lambda_<k>`; the key is `k`, the owner the
    symbol of the spec whose final body holds it.
  - `tail` and `lazy`: a local tail-recursive function or a lazy thunk; the key
    is `<disp>$<k>` (`<arity>$<k>` for a thunk), the owner the enclosing
    function's symbol.
  - `typekey`: a type registered for the type table; the key is its unprobed
    stable key (`StableNames.typeKey`), the owner `-`, and the name the id code
    generation wrote (its descriptor symbol with `names.typeDescs`).
  - `srclambda`: not emitted, but the identity monomorphization writes a source
    lambda by inside member keys (`FreeLocals.lambdaHolders`); the owner is its
    holder.

The dump is written only on request and changes nothing that is emitted.

@docs graphRows, trailerRows, localRows, typeRows, render
@docs globalName

-}

import Array
import Compiler.Elm.ModuleName as ModuleName
import Compiler.GenerateMlir.Context as Ctx
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.StableNames as StableNames
import Dict exposing (Dict)
import Mlir.Mlir exposing (MlirAttr(..), MlirOp)
import Set


{-| A global's name as the dump writes it.
-}
globalName : Mono.Global -> String
globalName global =
    case global of
        Mono.Global (ModuleName.Canonical ( author, project ) moduleName) name ->
            author ++ "/" ++ project ++ "/" ++ moduleName ++ "." ++ name

        Mono.Accessor field ->
            "accessor:" ++ field


row : List String -> String
row =
    String.join "\t"


{-| The rows of the specs and closures of the final graph: one per spec with a
node (`spec`, `caf`, `hoist` or `legacy`) and one per closure
(`StableNames.lambdaSymbols`, as code generation names them).
-}
graphRows : Mono.MonoGraph -> List String
graphRows (Mono.MonoGraph { nodes, registry }) =
    let
        specRow i =
            let
                sym =
                    StableNames.symbolOf registry i

                owner =
                    case Array.get i registry.reverseMapping |> Maybe.andThen identity of
                        Just ( g, _ ) ->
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
                            Just ( owner, k ) ->
                                row [ "lambda", k, owner, sym ]

                            Nothing ->
                                row [ "lambda", "?", "?", sym ]
                    )
    in
    specRows ++ lambdaRows


{-| The rows code generation alone knows, from the context after the lambdas
and `lambdaSymbols`, the symbols of the functions generated for them: one per
local tail-recursive function and lazy thunk (by its emitted `func.func`
symbol, a `$cap` suffix dropped), and one per registered type.
-}
trailerRows : Ctx.Context -> List String -> List String
trailerRows ctx lambdaSymbols =
    localRows lambdaSymbols ++ typeRows ctx


{-| The rows of `trailerRows` of the local functions among `lambdaSymbols`. -}
localRows : List String -> List String
localRows lambdaSymbols =
    lambdaSymbols
        |> List.filterMap (\name -> localRow (dropSuffix "$cap" name))


{-| The rows of `trailerRows` of the types registered in `ctx`. With output
units that are fragments of their own (plans/incremental-front-end-04-mlir-fragment-cache.md
C2) each unit has its own registry, and the rows of all of them together are
the program's (`render` drops the repeats).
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


{-| The row of a local function's symbol `_tail_<disp>$<k>$<enclosing>` or
`_lazy<n>$<k>$<enclosing>`; `Nothing` for any other symbol.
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


{-| The dump's text: `monoRows` (`MemberNames.dumpRows`: `srclambda` rows,
and `@spec` rows whose extra column is appended to the `spec` row of the same
symbol) and the other rows, deduplicated and sorted, one per line.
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


{-| The symbol's part after its last `_$_`, or `-`.
-}
suffix : String -> String
suffix sym =
    case splitLast "_$_" sym of
        Just ( _, s ) ->
            s

        Nothing ->
            "-"


{-| Splits at the last occurrence of `sep`.
-}
splitLast : String -> String -> Maybe ( String, String )
splitLast sep s =
    case List.reverse (String.indexes sep s) of
        i :: _ ->
            Just ( String.left i s, String.dropLeft (i + String.length sep) s )

        [] ->
            Nothing


dropSuffix : String -> String -> String
dropSuffix sfx s =
    if String.endsWith sfx s then
        String.dropRight (String.length sfx) s

    else
        s
