module Compiler.GenerateMlir.ConstThunks exposing (build, report)

{-| A top-level value that is not a function is compiled as a _thunk_: a function
of no parameters, which a reference to the value normally calls. Behind a call, the value
of a constant such as `pi` or `2 * 1024` is not there to be folded into the code
that uses it. This module decides which thunks are simple and pure enough that the
back end may emit the thunk's own body at a reference instead of the call. Such a
thunk is a _constant thunk_.

`build` returns the bodies of the admitted thunks by SpecId, for the
`ConstThunkRef` entries of `Compiler.GenerateMlir.Context`'s `arity0BySpec`.
The graph is not changed, and the thunk's own function is still emitted, as
`Context` describes for that table.

A _candidate_ is a `MonoDefine` whose signature has no parameters, other than
the program's static `main`. Which candidates are admitted depends on the
_phase_, an integer that turns the analysis on in steps.

At phase 1 or above, a candidate is admitted when its body is a literal other
than a String, `()`, a kernel float constant (`pi` or `e`), or a reference to
another nullary spec that is a null-cons constant, a well-known constant such
as `Nothing` (the `nullCons` and `constCtor` maps `build` is given), or itself
an admitted thunk.

At phase 2 or above, a candidate is also admitted when its body is _closed_:
built from those phase-1 shapes, references to locals its own `let`s bind,
`let`s that bind with a plain definition, and saturated calls that lower to
pure arithmetic, with at most `maxNodes` nodes in all. A call qualifies when
its callee is a kernel function, or an elm/core global given all its
arguments, that `Compiler.IR.Kernel.Intrinsics` maps to an operation this module
counts as pure arithmetic, or kernel `Basics.logBase` with two arguments.
Integer power is among the operations that are not counted.

A thunk whose classification leads back to itself crashes the compile.

`report` runs the same analysis to produce a census of it.

@docs build, report

-}

import Array exposing (Array)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.GenerateMlir.Context as Ctx
import Compiler.IR.Kernel.Intrinsics as KernelIntrinsics
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Dict
import Kv exposing (Kv)
import Set
import System.Crash


{-| What the analysis needs about the program, and the phase it runs at.

`mainSpec` is the static `main`, which is never a candidate. `nullCons` and
`constCtor` are the null-cons and well-known-constant maps, consulted only for
whether they contain a spec.

-}
type alias Env =
    { phase : Int
    , registry : Mono.SpecializationRegistry
    , signatures : Array (Maybe Ctx.FuncSignature)
    , nodes : Array (Maybe Mono.MonoNode)
    , mainSpec : Int
    , nullCons : Kv Int Int
    , constCtor : Kv Int String
    }


{-| The outcome of classifying one spec: admitted as a constant thunk or not.

`Admit` carries the shape that admitted it: `"literal"`, `"unit"`, `"kconst"`
(a kernel float constant), `"alias"` or `"closed"`, and the admitted body.

`Refuse` carries the reason, a short word such as `"str"`, `"size"` or
`"notThunk"`.

-}
type Verdict
    = Admit String Mono.MonoExpr
    | Refuse String


{-| The largest number of nodes a closed body may have and still be admitted.
-}
maxNodes : Int
maxNodes =
    24


{-| Returns the body of every admitted constant thunk, keyed by its SpecId,
given the phase, the program's specs, the static main, and the null-cons and
well-known-constant maps. At phase 0 or below the result is empty.
-}
build :
    Int
    -> Mono.SpecializationRegistry
    -> Array (Maybe Ctx.FuncSignature)
    -> Array (Maybe Mono.MonoNode)
    -> Mono.MainInfo
    -> Kv Int Int
    -> Kv Int String
    -> Kv Int Mono.MonoExpr
build phase registry signatures nodes main nullCons constCtor =
    if phase <= 0 then
        Kv.empty

    else
        let
            env =
                mkEnv phase registry signatures nodes main nullCons constCtor

            verdicts =
                classifyAll env
        in
        Dict.foldl
            (\specId v acc ->
                case v of
                    Admit _ body ->
                        Kv.insert specId body acc

                    Refuse _ ->
                        acc
            )
            Kv.empty
            verdicts


{-| Builds the analysis environment from `build`'s arguments.
-}
mkEnv :
    Int
    -> Mono.SpecializationRegistry
    -> Array (Maybe Ctx.FuncSignature)
    -> Array (Maybe Mono.MonoNode)
    -> Mono.MainInfo
    -> Kv Int Int
    -> Kv Int String
    -> Env
mkEnv phase registry signatures nodes main nullCons constCtor =
    { phase = phase
    , registry = registry
    , signatures = signatures
    , nodes = nodes
    , mainSpec =
        case main of
            Mono.StaticMain s ->
                s
    , nullCons = nullCons
    , constCtor = constCtor
    }


{-| Returns the verdict for every candidate, visiting the specs in SpecId order.

The verdicts are memoised as they are found, because an alias or a closed body
can need the verdict of a thunk it references.

-}
classifyAll : Env -> Dict.Dict Int Verdict
classifyAll env =
    Tuple.second
        (Array.foldl
            (\_ ( specId, memo ) ->
                ( specId + 1
                , case candidateBody env specId of
                    Just _ ->
                        Tuple.second (verdictOf env Set.empty specId memo)

                    Nothing ->
                        memo
                )
            )
            ( 0, Dict.empty )
            env.nodes
        )


{-| Returns the body of a spec that is a candidate, a `MonoDefine` with no
parameters that is not the static `main`, and `Nothing` for any other spec.
-}
candidateBody : Env -> Int -> Maybe Mono.MonoExpr
candidateBody env specId =
    if env.mainSpec == specId then
        Nothing

    else
        case ( Array.get specId env.nodes, Array.get specId env.signatures ) of
            ( Just (Just (Mono.MonoDefine body _)), Just (Just sig) ) ->
                if List.isEmpty sig.paramTypes then
                    Just body

                else
                    Nothing

            _ ->
                Nothing


{-| Returns the verdict for a spec, and the memo extended with it.

A spec that is not a candidate is refused, and that refusal is not memoised.
A spec in `inProgress` is already being classified further up, so reaching it
again means that values with no parameters refer to each other in a cycle. Elm
rejects such a recursive group in source code, so this is taken for a compiler
bug and crashes the compile.

-}
verdictOf : Env -> Set.Set Int -> Int -> Dict.Dict Int Verdict -> ( Verdict, Dict.Dict Int Verdict )
verdictOf env inProgress specId memo =
    case Dict.get specId memo of
        Just v ->
            ( v, memo )

        Nothing ->
            if Set.member specId inProgress then
                System.Crash.crash
                    ("ConstThunks.verdictOf: cycle of nullary values through SpecId "
                        ++ String.fromInt specId
                        ++ " (the canonicalizer rejects recursive values with no parameters)"
                    )

            else
                case candidateBody env specId of
                    Just body ->
                        let
                            ( v, memo1 ) =
                                classifyBody env (Set.insert specId inProgress) body memo
                        in
                        ( v, Dict.insert specId v memo1 )

                    Nothing ->
                        ( Refuse "notThunk", memo )


{-| Returns the verdict for a candidate's body: a phase-1 shape first, then,
at phase 2 or above, a closed body within `maxNodes`.
-}
classifyBody : Env -> Set.Set Int -> Mono.MonoExpr -> Dict.Dict Int Verdict -> ( Verdict, Dict.Dict Int Verdict )
classifyBody env inProgress body memo =
    case phase1Class env inProgress body memo of
        ( Just cls, memo1 ) ->
            ( Admit cls body, memo1 )

        ( Nothing, memo1 ) ->
            if env.phase < 2 then
                ( Refuse (refuseReason body), memo1 )

            else
                let
                    ( ok, size, memo2 ) =
                        closed env inProgress Set.empty body memo1
                in
                if ok && size <= maxNodes then
                    ( Admit "closed" body, memo2 )

                else if ok then
                    ( Refuse "size", memo2 )

                else
                    ( Refuse (refuseReason body), memo2 )


{-| Returns the class of a body that is a phase-1 shape, or `Nothing`.

A reference to another spec is an alias when that spec has no parameters and
is in the null-cons or well-known-constant map, or is itself admitted.

-}
phase1Class : Env -> Set.Set Int -> Mono.MonoExpr -> Dict.Dict Int Verdict -> ( Maybe String, Dict.Dict Int Verdict )
phase1Class env inProgress body memo =
    case body of
        Mono.MonoLiteral lit _ ->
            case lit of
                Mono.LStr _ ->
                    ( Nothing, memo )

                _ ->
                    ( Just "literal", memo )

        Mono.MonoUnit ->
            ( Just "unit", memo )

        Mono.MonoVarKernel _ _ home name _ ->
            case KernelIntrinsics.kernelFloatConstant home name of
                Just _ ->
                    ( Just "kconst", memo )

                _ ->
                    ( Nothing, memo )

        Mono.MonoVarGlobal _ target _ ->
            if not (isNullaryTarget env target) then
                ( Nothing, memo )

            else if Kv.member target env.nullCons || Kv.member target env.constCtor then
                ( Just "alias", memo )

            else
                case verdictOf env inProgress target memo of
                    ( Admit _ _, memo1 ) ->
                        ( Just "alias", memo1 )

                    ( Refuse _, memo1 ) ->
                        ( Nothing, memo1 )

        _ ->
            ( Nothing, memo )


{-| Tells whether a spec's signature has no parameters.
-}
isNullaryTarget : Env -> Int -> Bool
isNullaryTarget env target =
    case Array.get target env.signatures of
        Just (Just sig) ->
            List.isEmpty sig.paramTypes

        _ ->
            False


{-| Tells whether `e` is closed, and how many nodes it has; `locals` are the
names the enclosing `let`s bind.

A `let` counts one node, and so does a call; a call's callee is not counted.
When `e` is not closed, the size is not meaningful.

-}
closed : Env -> Set.Set Int -> Set.Set String -> Mono.MonoExpr -> Dict.Dict Int Verdict -> ( Bool, Int, Dict.Dict Int Verdict )
closed env inProgress locals e memo =
    case e of
        Mono.MonoVarLocal name _ ->
            ( Set.member name locals, 1, memo )

        Mono.MonoLet (Mono.MonoDef name rhs) inner _ ->
            let
                ( okR, sR, memo1 ) =
                    closed env inProgress locals rhs memo
            in
            if not okR then
                ( False, 0, memo1 )

            else
                let
                    ( okB, sB, memo2 ) =
                        closed env inProgress (Set.insert name locals) inner memo1
                in
                ( okB, 1 + sR + sB, memo2 )

        Mono.MonoCall _ callee args resultType _ ->
            if not (pureCallee env callee args resultType) then
                ( False, 0, memo )

            else
                List.foldl
                    (\a ( ok, s, m ) ->
                        if not ok then
                            ( False, s, m )

                        else
                            let
                                ( okA, sA, m1 ) =
                                    closed env inProgress locals a m
                            in
                            ( okA, s + sA, m1 )
                    )
                    ( True, 1, memo )
                    args

        _ ->
            case phase1Class env inProgress e memo of
                ( Just _, memo1 ) ->
                    ( True, 1, memo1 )

                ( Nothing, memo1 ) ->
                    ( False, 0, memo1 )


{-| Tells whether a call to `callee` with `args` lowers to pure arithmetic.

A kernel callee qualifies through `pureIntrinsic`. A global callee qualifies
when it is an elm/core function given exactly as many arguments as it has
parameters, and its home and name select a pure intrinsic. Kernel
`Basics.logBase` qualifies with two arguments of any type.

-}
pureCallee : Env -> Mono.MonoExpr -> List Mono.MonoExpr -> Mono.MonoType -> Bool
pureCallee env callee args resultType =
    let
        argTypes =
            List.map Mono.typeOf args
    in
    case callee of
        Mono.MonoVarKernel _ _ "Basics" "logBase" _ ->
            List.length args == 2

        Mono.MonoVarKernel _ _ home name _ ->
            pureIntrinsic (KernelIntrinsics.kernelIntrinsic home name argTypes resultType)

        Mono.MonoVarGlobal _ target _ ->
            case ( Registry.lookupSpecKey target env.registry, Array.get target env.signatures ) of
                ( Just ( Mono.Global (ModuleName.Canonical pkg moduleName) name, _ ), Just (Just sig) ) ->
                    pkg
                        == Pkg.core
                        && List.length sig.paramTypes
                        == List.length args
                        && pureIntrinsic (KernelIntrinsics.kernelIntrinsic moduleName name argTypes resultType)

                _ ->
                    False

        _ ->
            False


{-| Tells whether an intrinsic is one of the numeric, Bool, Char, conversion
and Int, Float and Char comparison intrinsics this module treats as pure
arithmetic.

Among those excluded are integer power (`eco.int.pow`), the Array, String and List
intrinsics, the equality ones for types other than Int, Float and Char, and
`compare`.

-}
pureIntrinsic : Maybe (KernelIntrinsics.Intrinsic a) -> Bool
pureIntrinsic mi =
    case mi of
        Just (KernelIntrinsics.Operation operation) ->
            case operation of
                KernelIntrinsics.UnaryInt _ _ ->
                    True

                KernelIntrinsics.BinaryInt { op } _ _ ->
                    op /= "eco.int.pow"

                KernelIntrinsics.UnaryFloat _ _ ->
                    True

                KernelIntrinsics.BinaryFloat _ _ _ ->
                    True

                KernelIntrinsics.UnaryBool _ _ ->
                    True

                KernelIntrinsics.BinaryBool _ _ _ ->
                    True

                KernelIntrinsics.IntToFloat _ ->
                    True

                KernelIntrinsics.FloatToInt _ _ ->
                    True

                KernelIntrinsics.IntComparison _ _ _ ->
                    True

                KernelIntrinsics.FloatComparison _ _ _ ->
                    True

                KernelIntrinsics.CharComparison _ _ _ ->
                    True

                KernelIntrinsics.FloatClassify _ _ ->
                    True

                KernelIntrinsics.CharToInt _ ->
                    True

                KernelIntrinsics.CharFromInt _ ->
                    True

                _ ->
                    False

        Just (KernelIntrinsics.ConstructList _ _ _) ->
            False

        Nothing ->
            False


{-| Returns the census's refusal reason for a body, from its outermost form.
-}
refuseReason : Mono.MonoExpr -> String
refuseReason body =
    case body of
        Mono.MonoLiteral (Mono.LStr _) _ ->
            "str"

        Mono.MonoCall _ _ _ _ _ ->
            "call"

        Mono.MonoLet _ _ _ ->
            "let"

        Mono.MonoIf _ _ _ ->
            "if"

        Mono.MonoVarGlobal _ _ _ ->
            "aliasTarget"

        _ ->
            "other"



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
admitted, which it is not in `build`. At phase 0 thunks are counted as admitted
too, though `build` admits none.

-}
report :
    Int
    -> Mono.SpecializationRegistry
    -> Array (Maybe Ctx.FuncSignature)
    -> Array (Maybe Mono.MonoNode)
    -> Mono.MainInfo
    -> Kv Int Int
    -> Kv Int String
    -> String
report phase registry signatures nodes main nullCons constCtor =
    let
        env =
            mkEnv (max phase 2) registry signatures nodes main nullCons constCtor

        verdicts =
            classifyAll env

        count key =
            Dict.foldl
                (\_ v n ->
                    if verdictKey v == key then
                        n + 1

                    else
                        n
                )
                0
                verdicts

        admitted =
            Dict.filter
                (\_ v ->
                    case v of
                        Admit cls _ ->
                            phase >= 2 || cls /= "closed"

                        Refuse _ ->
                            False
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
                    case Registry.lookupSpecKey specId registry of
                        Just ( Mono.Global _ name, _ ) ->
                            if List.member name hot then
                                case Array.get specId nodes of
                                    Just (Just (Mono.MonoDefine body _)) ->
                                        ("[const-thunks]   " ++ name ++ " (spec " ++ String.fromInt specId ++ ") " ++ verdictKey v ++ ": " ++ showExpr registry 4 body)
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


{-| Returns the census key of a verdict: the class, or the reason after a `!`.
-}
verdictKey : Verdict -> String
verdictKey v =
    case v of
        Admit cls _ ->
            cls

        Refuse r ->
            "!" ++ r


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
countRefs : Dict.Dict Int Verdict -> List Mono.MonoExpr -> Int
countRefs admitted exprs =
    List.foldl (\e n -> n + countRefsExpr admitted e) 0 exprs


{-| Counts the static references to admitted thunks in one expression.
-}
countRefsExpr : Dict.Dict Int Verdict -> Mono.MonoExpr -> Int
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
showExpr : Mono.SpecializationRegistry -> Int -> Mono.MonoExpr -> String
showExpr registry depth e =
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
                case Registry.lookupSpecKey s registry of
                    Just ( Mono.Global _ name, _ ) ->
                        "@" ++ name

                    _ ->
                        "@" ++ String.fromInt s

            Mono.MonoVarKernel _ _ home name _ ->
                "K." ++ home ++ "." ++ name

            Mono.MonoCall _ f args _ _ ->
                "(" ++ String.join " " (showExpr registry (depth - 1) f :: List.map (showExpr registry (depth - 1)) args) ++ ")"

            Mono.MonoLet (Mono.MonoDef n rhs) body _ ->
                "(let " ++ n ++ " " ++ showExpr registry (depth - 1) rhs ++ " " ++ showExpr registry (depth - 1) body ++ ")"

            Mono.MonoIf _ _ _ ->
                "(if …)"

            _ ->
                "<expr>"
