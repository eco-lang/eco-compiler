module Compiler.MonoOpt.CsePurity exposing
    ( Facts(..), factsOf
    , isSafeCall, isSafeExpr
    , costOf, countLocalUses
    )

{-| Common subexpression elimination (CSE) merges structurally equal expressions
into one shared value, which is right only if the program cannot tell that the
work was done once. This module tests an expression for that. Its answer is an
approximation.

Two kinds of callee need two kinds of answer.

A kernel, a function implemented outside Elm, that the expression itself mentions
is judged by its row in `Compiler.IR.Kernel.Facts`: it is accepted only if
`hoistableFor` is `True`, which it is not for a kernel without a row.

A global spec, one specialization of a top-level Elm definition, is judged
transitively, because a function that calls `Debug.log` somewhere inside it
looks as innocent at its call site as one that does not. `factsOf` says what the spec's own
node tells, and `Compiler.MonoOpt.CsePurityRun` puts these facts of the whole program together
to the set of specs that `isSafeExpr` asks.

Some things are not seen. A spec whose body mentions a kernel with effects
outside `Debug` is not made unsafe by it. The expressions a closure captures are
not looked at, though its body is. And a call of a function value that is not
named at the call, such as a parameter, is accepted whatever function it holds.

The rest of the module is a cost measure, `costOf`, and a use counter,
`countLocalUses`.

@docs Facts, factsOf
@docs isSafeCall, isSafeExpr
@docs costOf, countLocalUses

-}

import Compiler.Core.Name exposing (Name)
import Compiler.IR.Kernel.Facts as KernelFacts
import Compiler.IR.Mono as Mono exposing (MonoExpr(..))
import Compiler.IR.Mono.Reads as Reads
import Data.NonEmptyList as NE


{-| What one spec's node says about whether equal calls of the spec may be merged, before the specs it mentions are
looked at.

  - `Computes`: the spec has a body. The body mentions no `Debug` kernel when the flag is `True`, and mentions the specs of the
    list, each once per mention. The list can be incomplete when the flag is `False`.
  - `Constructs`: the spec is a constructor or a value of an enumeration. It does nothing but build a value.
  - `Unknown`: any other spec. Nothing is known of what it does.

-}
type Facts
    = Computes Bool (List Mono.SpecId)
    | Constructs
    | Unknown



-- KERNEL CALLS


{-| Returns whether equal calls of the kernel `name` in module `prefix.Kernel.home`
may be merged, as `KernelFacts.hoistableFor` answers, which is `False` for a
kernel without a row.
-}
kernelCseSafe : Name -> Name -> Name -> Bool
kernelCseSafe prefix home name =
    KernelFacts.hoistableFor ( prefix, home, name )



-- GLOBAL SPECS


{-| Returns what `node` itself says of its spec. The expressions a closure captures are not looked at.
-}
factsOf : Mono.MonoNode -> Facts
factsOf node =
    case bodyOf node of
        Just body ->
            let
                ( direct, callees ) =
                    scanBody body
            in
            Computes direct callees

        Nothing ->
            if isPureConstruction node then
                Constructs

            else
                Unknown


{-| Returns whether a node is a `MonoCtor` or a `MonoEnum`, the specs that build
a value and so cannot reach `Debug`.
-}
isPureConstruction : Mono.MonoNode -> Bool
isPureConstruction node =
    case node of
        Mono.MonoCtor _ _ _ ->
            True

        Mono.MonoEnum _ _ _ _ ->
            True

        _ ->
            False


{-| Returns the expression a node is defined by, for a `MonoDefine`, a
`MonoTailFunc` and the two port kinds, and `Nothing` for every other node.
-}
bodyOf : Mono.MonoNode -> Maybe MonoExpr
bodyOf node =
    case node of
        Mono.MonoDefine body _ ->
            Just body

        Mono.MonoTailFunc _ body _ ->
            Just body

        Mono.MonoPortIncoming body _ ->
            Just body

        Mono.MonoPortOutgoing body _ ->
            Just body

        _ ->
            Nothing


{-| Returns whether `root` mentions no `Debug` kernel, and the ids of the global
specs it mentions, whether called or only referred to. An id is listed once per
mention.

The walk stops collecting at the first `Debug` kernel, so after a `False` the
list can be incomplete. The expressions a closure captures are not visited, as
`foldChildren` describes, so what they mention is in neither answer.

-}
scanBody : MonoExpr -> ( Bool, List Mono.SpecId )
scanBody root =
    let
        go expr ( ok, callees ) =
            if not ok then
                ( False, callees )

            else
                case expr of
                    MonoVarKernel _ _ home _ _ ->
                        ( home /= "Debug", callees )

                    MonoVarGlobal _ sid _ ->
                        ( True, sid :: callees )

                    MonoCall _ func args _ _ ->
                        List.foldl go (go func ( ok, callees )) args

                    _ ->
                        foldChildren go ( ok, callees ) expr
    in
    go root ( True, [] )


{-| Returns whether an expression may be merged with a structurally equal one: `Known ()` or `Absent`.

Each kernel it mentions must pass `KernelFacts.hoistableFor`, each global spec
it mentions must be in `mergeable`, the `mergeableSpecs` of `CsePurityRun.analyze`, and it must contain no
closure and no tail call. Kernels inside a mentioned global spec are not checked
here; that spec's place in `mergeableSpecs` stands for them, and it says nothing
about kernels outside `Debug`. A call through a local variable is accepted
whatever function the variable holds.

-}
isSafeExpr : Reads.SpecSet -> MonoExpr -> Reads.Read ()
isSafeExpr mergeable root =
    let
        ifSafe : Bool -> Reads.Read ()
        ifSafe safe =
            if safe then
                Reads.Known ()

            else
                Reads.Absent

        go : MonoExpr -> Reads.Read () -> Reads.Read ()
        go expr sofar =
            case sofar of
                Reads.Absent ->
                    Reads.Absent

                Reads.Known () ->
                    one expr

                Reads.NotLoaded miss ->
                    -- What follows can still say no without the specialization that is missing.
                    case one expr of
                        Reads.Absent ->
                            Reads.Absent

                        Reads.Known () ->
                            Reads.NotLoaded miss

                        Reads.NotLoaded another ->
                            Reads.NotLoaded (Reads.both miss another)

        one : MonoExpr -> Reads.Read ()
        one expr =
            case expr of
                MonoVarKernel _ prefix home name _ ->
                    ifSafe (kernelCseSafe prefix home name)

                MonoVarGlobal _ sid _ ->
                    Reads.has sid mergeable

                MonoClosure _ _ _ ->
                    Reads.Absent

                MonoTailCall _ _ _ ->
                    Reads.Absent

                _ ->
                    foldChildren go (Reads.Known ()) expr
    in
    one root


{-| Returns `isSafeExpr` for a `MonoCall`, and `Absent` for any other
expression.
-}
isSafeCall : Reads.SpecSet -> MonoExpr -> Reads.Read ()
isSafeCall mergeable expr =
    case expr of
        MonoCall _ _ _ _ _ ->
            isSafeExpr mergeable expr

        _ ->
            Reads.Absent



-- COST


{-| Returns an approximate size of an expression.

A list, tuple or record creation costs 3 plus its parts, a call costs 5 plus
its function and arguments, whatever the callee, and a record access costs 1
plus its record. Every other expression costs 1, however large it is.

-}
costOf : MonoExpr -> Int
costOf expr =
    case expr of
        MonoList _ items _ ->
            3 + List.foldl (\i n -> n + costOf i) 0 items

        MonoCall _ func args _ _ ->
            5 + costOf func + List.foldl (\a n -> n + costOf a) 0 args

        MonoRecordCreate fields _ ->
            3 + List.foldl (\( _, e ) n -> n + costOf e) 0 fields

        MonoTupleCreate _ items _ ->
            3 + List.foldl (\i n -> n + costOf i) 0 (Mono.tupleToList items)

        MonoRecordAccess inner _ _ ->
            1 + costOf inner

        _ ->
            1



-- LOCAL USES


{-| Returns the number of `MonoVarLocal` occurrences of `name` in `root`.

Names are compared without regard to scope, so a reference to a different
binding with the same name is counted too. Among the uses not counted are those in an
expression a closure captures, the variable a `case` matches, and the root of a
destructuring or decision-tree path. So 0 does not prove that the variable is
unused.

-}
countLocalUses : Name -> MonoExpr -> Int
countLocalUses name root =
    let
        go expr n =
            case expr of
                MonoVarLocal v _ ->
                    if v == name then
                        n + 1

                    else
                        n

                _ ->
                    foldChildren go n expr
    in
    go root 0


{-| Folds `f` over the immediate sub-expressions of `expr`, left to right.

A `case` contributes the expressions in its decider's inline leaves and then the
branches in its jump list. A `let` contributes the bound expression of its definition and then
its body. A closure contributes only its body: the expressions it captures are
not visited.

The match lists every `MonoExpr` constructor, so a new one is a compile error
here rather than a case silently skipped.

-}
foldChildren : (MonoExpr -> a -> a) -> a -> MonoExpr -> a
foldChildren f acc expr =
    case expr of
        MonoLiteral _ _ ->
            acc

        MonoVarLocal _ _ ->
            acc

        MonoVarGlobal _ _ _ ->
            acc

        MonoVarKernel _ _ _ _ _ ->
            acc

        MonoUnit ->
            acc

        MonoAccessorValue _ _ _ ->
            acc

        MonoList _ items _ ->
            List.foldl f acc items

        MonoClosure _ body _ ->
            f body acc

        MonoCall _ func args _ _ ->
            List.foldl f (f func acc) args

        MonoTailCall _ args _ ->
            List.foldl (\( _, e ) a -> f e a) acc args

        MonoIf branches final _ ->
            f final (List.foldl (\( c, t ) a -> f t (f c a)) acc branches)

        MonoLet def body _ ->
            f body (f (defBound def) acc)

        MonoDestruct _ body _ ->
            f body acc

        MonoCase _ _ decider branches _ ->
            List.foldl (\( _, e ) a -> f e a)
                (foldDecider f acc decider)
                branches

        MonoRecordCreate fields _ ->
            List.foldl (\( _, e ) a -> f e a) acc fields

        MonoRecordAccess inner _ _ ->
            f inner acc

        MonoRecordUpdate inner updates _ ->
            List.foldl (\( _, e ) a -> f e a) (f inner acc) updates

        MonoTupleCreate _ items _ ->
            List.foldl f acc (Mono.tupleToList items)


{-| Folds `f` over the expressions in a decider's inline leaves, a `Chain`'s success
side before its failure side and a `FanOut`'s edges before its fallback. A jump
leaf contributes nothing.
-}
foldDecider : (MonoExpr -> a -> a) -> a -> Mono.Decider Mono.MonoChoice -> a
foldDecider f acc decider =
    case decider of
        Mono.Leaf (Mono.Inline e) ->
            f e acc

        Mono.Leaf (Mono.Jump _) ->
            acc

        Mono.Chain _ success failure ->
            foldDecider f (foldDecider f acc success) failure

        Mono.FanOut _ tests fallback ->
            foldDecider f
                (List.foldl (\( _, d ) a -> foldDecider f a d) acc (NE.toList tests))
                fallback


{-| Returns the expression a local definition binds, which for a tail
definition is its body.
-}
defBound : Mono.MonoDef -> MonoExpr
defBound def =
    case def of
        Mono.MonoDef _ bound ->
            bound

        Mono.MonoTailDef _ _ bound ->
            bound
