module Compiler.GenerateMlir.ConstThunksRun exposing (Program, decide, report)

{-| Decides which thunks of a program are constant thunks (`Compiler.GenerateMlir.ConstThunks`, which has the
terms used here), from what each one asks of others, and counts for a report.

The decision needs what all thunks that may be admitted ask. For the ones that have not changed that can come
from an earlier build. Whether a thunk is admitted can still change when it did not, because one that it refers
to is admitted no longer, or is so now. The bodies are not needed.

A thunk that leads back to itself crashes the compile. Elm rejects such values in source code, so this is taken
for a compiler bug.

@docs Program, decide, report

-}

import Array exposing (Array)
import Compiler.GenerateMlir.ConstThunks as ConstThunks
import Compiler.GenerateMlir.Context as Ctx
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Data.BitSet as BitSet exposing (BitSet)
import Dict exposing (Dict)
import Set exposing (Set)
import System.Crash exposing (crash)


{-| What the decision asks about the specs of a program: the global of each and the number of its parameters, those that
are a null-cons or a well-known constant, and the program's `main`, which is never a constant thunk.
-}
type alias Program =
    { globals : Reads.SpecTable Mono.Global
    , arities : Reads.SpecTable Int
    , constants : Reads.SpecTable ()
    , main : Mono.SpecId
    }


{-| Returns the constant thunks, given what each thunk asks that may be admitted.
-}
decide : Program -> Reads.SpecTable (List ConstThunks.Ask) -> BitSet
decide program rows =
    let
        classOf : Int -> Maybe ConstThunks.Class
        classOf specId =
            if specId == program.main then
                Nothing

            else
                Reads.wholeAnswer (Reads.ofSpec specId rows)
                    |> Maybe.map (\asks -> { shape = "", tooBig = False, asks = asks })
    in
    List.foldl (\( specId, _ ) memo -> Tuple.second (verdictOf program classOf Set.empty specId memo)) Dict.empty (Reads.wholeRows rows)
        |> Dict.foldl
            (\specId verdict acc ->
                if verdict == Admitted then
                    BitSet.insertGrowing specId acc

                else
                    acc
            )
            BitSet.empty


{-| The outcome for a thunk: admitted, refused only for its size, or refused.
-}
type Verdict
    = Admitted
    | TooBig
    | Refused


{-| Returns the verdict for a spec, and the verdicts found so far, `memo`, extended with it and those it
needed. A spec that `classOf` has nothing for is refused, which is not kept.

A spec in `inProgress` is already being judged further up, so reaching it again is a cycle.

-}
verdictOf : Program -> (Int -> Maybe ConstThunks.Class) -> Set Int -> Int -> Dict Int Verdict -> ( Verdict, Dict Int Verdict )
verdictOf program classOf inProgress specId memo =
    case Dict.get specId memo of
        Just verdict ->
            ( verdict, memo )

        Nothing ->
            if Set.member specId inProgress then
                crash
                    ("ConstThunks.verdictOf: cycle of nullary values through SpecId "
                        ++ String.fromInt specId
                        ++ " (the canonicalizer rejects recursive values with no parameters)"
                    )

            else
                case classOf specId of
                    Just class ->
                        let
                            ( hold, memo1 ) =
                                allHold program classOf (Set.insert specId inProgress) class.asks memo

                            verdict : Verdict
                            verdict =
                                if not hold then
                                    Refused

                                else if class.tooBig then
                                    TooBig

                                else
                                    Admitted
                        in
                        ( verdict, Dict.insert specId verdict memo1 )

                    Nothing ->
                        ( Refused, memo )


{-| Returns whether everything in `asks` holds, and `memo` extended.
-}
allHold : Program -> (Int -> Maybe ConstThunks.Class) -> Set Int -> List ConstThunks.Ask -> Dict Int Verdict -> ( Bool, Dict Int Verdict )
allHold program classOf inProgress asks memo =
    case asks of
        [] ->
            ( True, memo )

        ask :: rest ->
            let
                ( holds, memo1 ) =
                    case ask of
                        ConstThunks.Constant target ->
                            if arityOf program target /= Just 0 then
                                ( False, memo )

                            else if Reads.wholeAnswer (Reads.ofSpec target program.constants) == Just () then
                                ( True, memo )

                            else
                                verdictOf program classOf inProgress target memo
                                    |> Tuple.mapFirst ((==) Admitted)

                        ConstThunks.PureCall target argTypes resultType ->
                            ( case ( Reads.wholeAnswer (Reads.ofSpec target program.globals), arityOf program target ) of
                                ( Just global, Just arity ) ->
                                    ConstThunks.isPureCall global arity argTypes resultType

                                _ ->
                                    False
                            , memo
                            )
            in
            if holds then
                allHold program classOf inProgress rest memo1

            else
                ( False, memo1 )


{-| Returns the number of parameters of a spec, or `Nothing` when it has no node.
-}
arityOf : Program -> Int -> Maybe Int
arityOf program specId =
    Reads.wholeAnswer (Reads.ofSpec specId program.arities)



-- ====== CENSUS ======


{-| Returns a census of the analysis, as lines of text.

The first line gives the phase, the number of candidates and of admitted
thunks, and the count of each class and refusal reason. It ends with a count of
the static references to admitted thunks that are found in define,
tail-function and port bodies. Each further line shows a candidate whose name is
one of `hashBase`, `branchFactor`, `shiftStep`, `bitMask` or `wordSize`, with its
verdict and its body, abbreviated.

The verdicts are computed at phase 2 or above whatever `phase` is. Below phase
2, closed thunks are left out of the admitted count and the reference sites,
but are still counted as `closed`, and an alias of a closed thunk counts as
admitted, which it is not in `decide`. At phase 0 thunks are counted as admitted
too, though none is.

-}
report : Int -> Program -> Array (Maybe Mono.MonoNode) -> String
report phase program nodes =
    let
        bodies : Dict Int Mono.MonoExpr
        bodies =
            Array.foldl
                (\maybeNode ( specId, acc ) ->
                    ( specId + 1
                    , case Maybe.andThen ConstThunks.nullaryBody maybeNode of
                        Just body ->
                            if specId == program.main then
                                acc

                            else
                                Dict.insert specId body acc

                        Nothing ->
                            acc
                    )
                )
                ( 0, Dict.empty )
                nodes
                |> Tuple.second

        classes : Dict Int ConstThunks.Class
        classes =
            Dict.foldl
                (\specId body acc ->
                    case ConstThunks.classify (max phase 2) body of
                        Just class ->
                            Dict.insert specId class acc

                        Nothing ->
                            acc
                )
                Dict.empty
                bodies

        decided : Dict Int Verdict
        decided =
            Dict.foldl (\specId _ memo -> Tuple.second (verdictOf program (\callee -> Dict.get callee classes) Set.empty specId memo)) Dict.empty classes

        -- For each candidate, the shape that admits it, or a `!` and why it is refused.
        verdicts : Dict Int String
        verdicts =
            Dict.map
                (\specId body ->
                    case ( Dict.get specId decided, Dict.get specId classes ) of
                        ( Just Admitted, Just class ) ->
                            class.shape

                        ( Just TooBig, _ ) ->
                            "!size"

                        _ ->
                            "!" ++ ConstThunks.refuseReason body
                )
                bodies

        count key =
            Dict.foldl
                (\_ v n ->
                    if v == key then
                        n + 1

                    else
                        n
                )
                0
                verdicts

        admitted =
            Dict.filter
                (\_ v ->
                    not (String.startsWith "!" v) && (phase >= 2 || v /= "closed")
                )
                verdicts

        sites =
            Array.foldl
                (\maybeNode n ->
                    case maybeNode of
                        Just node ->
                            n + countRefs admitted (nodeExprs node)

                        Nothing ->
                            n
                )
                0
                nodes

        hot =
            [ "hashBase", "branchFactor", "shiftStep", "bitMask", "wordSize" ]

        hotLines =
            Dict.foldl
                (\specId v acc ->
                    case Reads.wholeAnswer (Reads.ofSpec specId program.globals) of
                        Just (Mono.Global _ name) ->
                            if List.member name hot then
                                case Array.get specId nodes of
                                    Just (Just (Mono.MonoDefine body _)) ->
                                        ("[const-thunks]   " ++ name ++ " (spec " ++ String.fromInt specId ++ ") " ++ v ++ ": " ++ showExpr program 4 body)
                                            :: acc

                                    _ ->
                                        acc

                            else
                                acc

                        _ ->
                            acc
                )
                []
                verdicts
    in
    String.join "\n"
        (("[const-thunks] phase="
            ++ String.fromInt phase
            ++ " candidates="
            ++ String.fromInt (Dict.size verdicts)
            ++ " admitted="
            ++ String.fromInt (Dict.size admitted)
            ++ " literal="
            ++ String.fromInt (count "literal")
            ++ " unit="
            ++ String.fromInt (count "unit")
            ++ " kconst="
            ++ String.fromInt (count "kconst")
            ++ " alias="
            ++ String.fromInt (count "alias")
            ++ " closed="
            ++ String.fromInt (count "closed")
            ++ " refused: str="
            ++ String.fromInt (count "!str")
            ++ " call="
            ++ String.fromInt (count "!call")
            ++ " let="
            ++ String.fromInt (count "!let")
            ++ " if="
            ++ String.fromInt (count "!if")
            ++ " size="
            ++ String.fromInt (count "!size")
            ++ " aliasTarget="
            ++ String.fromInt (count "!aliasTarget")
            ++ " other="
            ++ String.fromInt (count "!other" + count "!notThunk")
            ++ " sites="
            ++ String.fromInt sites
         )
            :: List.reverse hotLines
        )


{-| Returns the expressions of a node that the census searches for references.
-}
nodeExprs : Mono.MonoNode -> List Mono.MonoExpr
nodeExprs node =
    case node of
        Mono.MonoDefine e _ ->
            [ e ]

        Mono.MonoTailFunc _ e _ ->
            [ e ]

        Mono.MonoPortIncoming e _ ->
            [ e ]

        Mono.MonoPortOutgoing e _ ->
            [ e ]

        _ ->
            []


{-| Counts the static references to admitted thunks in `exprs`.

The count is an approximation. The branches of a `case` that are held in its
decision tree are not searched, for example.

-}
countRefs : Dict Int String -> List Mono.MonoExpr -> Int
countRefs admitted exprs =
    List.foldl (\e n -> n + countRefsExpr admitted e) 0 exprs


{-| Counts the static references to admitted thunks in one expression.
-}
countRefsExpr : Dict Int String -> Mono.MonoExpr -> Int
countRefsExpr admitted e =
    case e of
        Mono.MonoVarGlobal _ s _ ->
            if Dict.member s admitted then
                1

            else
                0

        Mono.MonoList _ xs _ ->
            countRefs admitted xs

        Mono.MonoClosure info body _ ->
            countRefs admitted (body :: List.map (\( _, c, _ ) -> c) info.captures)

        Mono.MonoCall _ f args _ _ ->
            countRefs admitted (f :: args)

        Mono.MonoTailCall _ args _ ->
            countRefs admitted (List.map Tuple.second args)

        Mono.MonoIf branches final _ ->
            countRefs admitted (final :: List.concatMap (\( c, b ) -> [ c, b ]) branches)

        Mono.MonoLet def body _ ->
            case def of
                Mono.MonoDef _ rhs ->
                    countRefs admitted [ rhs, body ]

                Mono.MonoTailDef _ _ rhs ->
                    countRefs admitted [ rhs, body ]

        Mono.MonoDestruct _ body _ ->
            countRefsExpr admitted body

        Mono.MonoCase _ _ _ branches _ ->
            countRefs admitted (List.map Tuple.second branches)

        Mono.MonoRecordCreate fields _ ->
            countRefs admitted (List.map Tuple.second fields)

        Mono.MonoRecordAccess r _ _ ->
            countRefsExpr admitted r

        Mono.MonoRecordUpdate r fields _ ->
            countRefs admitted (r :: List.map Tuple.second fields)

        Mono.MonoTupleCreate _ xs _ ->
            countRefs admitted (Mono.tupleToList xs)

        _ ->
            0


{-| Returns a short S-expression for an expression, down to `depth` levels,
with `…` below that. A long String is cut short, and a form that has no notation
here is shown as `<expr>`.
-}
showExpr : Program -> Int -> Mono.MonoExpr -> String
showExpr program depth e =
    if depth <= 0 then
        "…"

    else
        case e of
            Mono.MonoLiteral lit _ ->
                case lit of
                    Mono.LBool b ->
                        if b then
                            "True"

                        else
                            "False"

                    Mono.LInt i ->
                        String.fromInt i

                    Mono.LFloat f ->
                        String.fromFloat f

                    Mono.LChar c ->
                        "'" ++ c ++ "'"

                    Mono.LStr s ->
                        "\"" ++ String.left 16 s ++ "\""

            Mono.MonoUnit ->
                "()"

            Mono.MonoVarLocal n _ ->
                n

            Mono.MonoVarGlobal _ s _ ->
                case Reads.wholeAnswer (Reads.ofSpec s program.globals) of
                    Just (Mono.Global _ name) ->
                        "@" ++ name

                    _ ->
                        "@" ++ String.fromInt s

            Mono.MonoVarKernel _ _ home name _ ->
                "K." ++ home ++ "." ++ name

            Mono.MonoCall _ f args _ _ ->
                "(" ++ String.join " " (showExpr program (depth - 1) f :: List.map (showExpr program (depth - 1)) args) ++ ")"

            Mono.MonoLet (Mono.MonoDef n rhs) body _ ->
                "(let " ++ n ++ " " ++ showExpr program (depth - 1) rhs ++ " " ++ showExpr program (depth - 1) body ++ ")"

            Mono.MonoIf _ _ _ ->
                "(if …)"

            _ ->
                "<expr>"
