module Compiler.GenerateMlir.ConstThunks exposing
    ( Thunk, thunkOf
    , Class, Ask(..), classify, nullaryBody, refuseReason, isPureCall
    )

{-| A top-level value that is not a function is compiled as a _thunk_: a function
of no parameters, which a reference to the value normally calls. Behind a call, the value
of a constant such as `pi` or `2 * 1024` is not there to be folded into the code
that uses it. This module decides which thunks are simple and pure enough that the
back end may emit the thunk's own body at a reference instead of the call. Such a
thunk is a _constant thunk_.

Whether a thunk is one depends on its body, and on other specs where the body refers to
them. `classify` looks at a body alone, and gives what must hold of the others (`Ask`) for it to
be admitted. `Compiler.GenerateMlir.ConstThunksRun` decides which thunks are, from what each one
asks and without the bodies. So what a thunk asks can be kept from an earlier build, under
its symbol and with the symbols of the specs asked about in place of their SpecIds, and
its body is needed only where it is emitted.

The graph is not changed, and the thunk's own function is still emitted, as
`Compiler.GenerateMlir.Context.Tables` describes for `constants`.

A _candidate_ is a `MonoDefine` whose signature has no parameters, other than
the program's static `main`. Which candidates are admitted depends on the
_phase_, an integer that turns the analysis on in steps.

At phase 1 or above, a candidate is admitted when its body is a literal other
than a String, `()`, a kernel float constant (`pi` or `e`), or a reference to
another nullary spec that is a null-cons constant, a well-known constant such
as `Nothing`, or itself an admitted thunk.

At phase 2 or above, a candidate is also admitted when its body is _closed_:
built from those phase-1 shapes, references to locals its own `let`s bind,
`let`s that bind with a plain definition, and saturated calls that lower to
pure arithmetic, with at most `maxNodes` nodes in all. A call qualifies when
its callee is a kernel function, or an elm/core global given all its
arguments, that `Compiler.IR.Kernel.Intrinsics` maps to an operation this module
counts as pure arithmetic, or kernel `Basics.logBase` with two arguments.
Integer power is among the operations that are not counted.

@docs Thunk, thunkOf
@docs Class, Ask, classify, nullaryBody, refuseReason, isPureCall

-}

import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.IR.Kernel.Intrinsics as KernelIntrinsics
import Compiler.IR.Mono as Mono
import Set exposing (Set)


{-| A thunk that may be admitted: what must hold of other specs for that, and its body.
-}
type alias Thunk =
    { asks : List Ask
    , body : Mono.MonoExpr
    }


{-| Something that must hold of another spec for a thunk to be admitted. `Constant` is that the
spec has no parameters and is a null-cons or a well-known constant, or an admitted thunk.
`PureCall` is that a call of it with arguments and a result of these types is pure
arithmetic (`isPureCall`).
-}
type Ask
    = Constant Mono.SpecId
    | PureCall Mono.SpecId (List Mono.MonoType) Mono.MonoType


{-| What a body alone says.

`shape` is the shape that admits it: `"literal"`, `"unit"`, `"kconst"` (a kernel float
constant), `"alias"` or `"closed"`. `tooBig` is set for a closed body with more than `maxNodes`
nodes, which is not admitted. `asks` is what must hold of other specs, in the order that the body
refers to them.

-}
type alias Class =
    { shape : String
    , tooBig : Bool
    , asks : List Ask
    }


{-| The largest number of nodes a closed body may have and still be admitted.
-}
maxNodes : Int
maxNodes =
    24


{-| Returns the thunk that a node may be, at this phase, or `Nothing` for a node that cannot be admitted
whatever holds of other specs.
-}
thunkOf : Int -> Mono.MonoNode -> Maybe Thunk
thunkOf phase node =
    if phase <= 0 then
        Nothing

    else
        case nullaryBody node of
            Just body ->
                case classify phase body of
                    Just class ->
                        if class.tooBig then
                            Nothing

                        else
                            Just { asks = class.asks, body = body }

                    Nothing ->
                        Nothing

            Nothing ->
                Nothing


{-| Returns the body of a definition that has no parameters.
-}
nullaryBody : Mono.MonoNode -> Maybe Mono.MonoExpr
nullaryBody node =
    case node of
        Mono.MonoDefine (Mono.MonoClosure info body tipe) _ ->
            if List.isEmpty info.params then
                Just (Mono.MonoClosure info body tipe)

            else
                Nothing

        Mono.MonoDefine body _ ->
            Just body

        _ ->
            Nothing


{-| Returns what a body says at this phase: a phase-1 shape, or at phase 2 or above a closed body. The result is
`Nothing` when the body is neither, whatever holds of other specs.
-}
classify : Int -> Mono.MonoExpr -> Maybe Class
classify phase body =
    case phase1Shape body of
        Just ( shape, asks ) ->
            Just { shape = shape, tooBig = False, asks = asks }

        Nothing ->
            if phase < 2 then
                Nothing

            else
                closed Set.empty body { size = 0, asks = [] }
                    |> Maybe.map (\found -> { shape = "closed", tooBig = found.size > maxNodes, asks = List.reverse found.asks })


{-| Returns the shape of a body of phase 1, with what it asks, or `Nothing`.
-}
phase1Shape : Mono.MonoExpr -> Maybe ( String, List Ask )
phase1Shape body =
    case body of
        Mono.MonoLiteral lit _ ->
            case lit of
                Mono.LStr _ ->
                    Nothing

                _ ->
                    Just ( "literal", [] )

        Mono.MonoUnit ->
            Just ( "unit", [] )

        Mono.MonoVarKernel _ _ home name _ ->
            KernelIntrinsics.kernelFloatConstant home name
                |> Maybe.map (\_ -> ( "kconst", [] ))

        Mono.MonoVarGlobal _ target _ ->
            Just ( "alias", [ Constant target ] )

        _ ->
            Nothing


{-| What a walk over a closed body has found so far: the number of nodes, and what they ask,
the last first.
-}
type alias Closed =
    { size : Int
    , asks : List Ask
    }


{-| Adds the nodes of `e` to `found`, or returns `Nothing` when `e` is not closed, whatever holds of other
specs. `locals` are the names the enclosing `let`s bind.

A `let` counts one node, and so does a call; a call's callee is not counted.

-}
closed : Set String -> Mono.MonoExpr -> Closed -> Maybe Closed
closed locals e found =
    case e of
        Mono.MonoVarLocal name _ ->
            if Set.member name locals then
                Just { found | size = found.size + 1 }

            else
                Nothing

        Mono.MonoLet (Mono.MonoDef name rhs) inner _ ->
            closed locals rhs { found | size = found.size + 1 }
                |> Maybe.andThen (closed (Set.insert name locals) inner)

        Mono.MonoCall _ callee args resultType _ ->
            calleeAsks callee (List.map Mono.typeOf args) resultType
                |> Maybe.andThen
                    (\asks ->
                        List.foldl
                            (\arg -> Maybe.andThen (closed locals arg))
                            (Just { size = found.size + 1, asks = asks ++ found.asks })
                            args
                    )

        _ ->
            phase1Shape e
                |> Maybe.map (\( _, asks ) -> { size = found.size + 1, asks = asks ++ found.asks })


{-| Returns what must hold for a call of `callee` to lower to pure arithmetic, or `Nothing` when it
does not.

A kernel callee qualifies through `pureIntrinsic`, and kernel `Basics.logBase` with two
arguments of any type. A global callee is asked about.

-}
calleeAsks : Mono.MonoExpr -> List Mono.MonoType -> Mono.MonoType -> Maybe (List Ask)
calleeAsks callee argTypes resultType =
    case callee of
        Mono.MonoVarKernel _ _ home name _ ->
            if
                if home == "Basics" && name == "logBase" then
                    List.length argTypes == 2

                else
                    pureIntrinsic (KernelIntrinsics.kernelIntrinsic home name argTypes resultType)
            then
                Just []

            else
                Nothing

        Mono.MonoVarGlobal _ target _ ->
            Just [ PureCall target argTypes resultType ]

        _ ->
            Nothing


{-| Tells whether a call of `global`, a function of `arity` parameters, lowers to pure arithmetic: it
is an elm/core function given exactly as many arguments, and its home and name select a pure
intrinsic.
-}
isPureCall : Mono.Global -> Int -> List Mono.MonoType -> Mono.MonoType -> Bool
isPureCall global arity argTypes resultType =
    case global of
        Mono.Global (ModuleName.Canonical pkg moduleName) name ->
            (pkg == Pkg.core)
                && (arity == List.length argTypes)
                && pureIntrinsic (KernelIntrinsics.kernelIntrinsic moduleName name argTypes resultType)

        Mono.Accessor _ ->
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
