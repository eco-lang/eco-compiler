module Compiler.MonoOpt.CallStaging exposing (annotateNode, Callee, calleeOf, calleeText)

{-| Code generation needs to know, at a call, how the function being called takes
its arguments. This module works out what the compiler can know of that for the
calls of one node, and writes it into each call's `CallInfo`. Where it cannot
tell, the `CallInfo` says so.

A function value can take its arguments in groups, called _stages_; the list of
group sizes is its _segmentation_, so a closure taking two arguments and
returning a closure that takes one has segmentation `[2, 1]`. A call follows one
of two _call models_. `StageCurried` calls an Elm closure, applied stage by
stage. `FlattenedExternal` calls a kernel function, an extern, a manager leaf or a
constructor, which takes all its arguments at once. The _source arity_ of a
callee is the number of arguments it still takes in its current stage, read from
the code that produces it. It can differ from what the callee's type suggests.

Where the way of the call is left to the runtime, it can also get the arity its callee's lambda
set agrees on (`setArity`), as a hint.

The module prefers what the code shows to what a type says.
A source arity counts as known when it can be read from the code that produces the
callee, such as a closure's parameter list, and not when only the callee's own
type gives it. The later stages are read in fewer cases: from a closure, by the
type of its body, and from some globals, by the closures they return. Two kinds
of `StageCurried` call are marked `CallSegmentationUnknown`, unless they are
`CallGenericApply`: one whose source arity is not known, and one that passes more
arguments than a known source arity while the later stages are unknown.

What another specialization shows is read from a table of `calleeOf`, and what members of a lambda set take from one of
`MemberArity.arities` (`Compiler.IR.Mono.Reads`). A callee that is not loaded and one that the program has no node for
would otherwise give the same `CallInfo`, one that is legal and slower or wrong.

@docs annotateNode, Callee, calleeOf, calleeText

-}

import Compiler.Core.Name exposing (Name)
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.MonoOpt.MemberArity as MemberArity
import Compiler.MonoOpt.ReturnArity as MonoReturnArity
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Hash
import Set exposing (Set)



-- WHAT IS KNOWN OF NAMES


{-| What the call annotation knows about the local names in scope where it
stands.

`varCallModel`, `varSourceArity` and `varBodyStageArities` hold a name's call
model, source arity and stages after the first, for `let`-bound names whose
bound expression shows them. `varSourceArity` also has local tail functions, and
closure captures whose arity is known. No entry is added for a function
parameter.

`dynamicParams` holds the function-typed parameters of the enclosing
`MonoTailFunc`. A call through one is `CallGenericApply`.

The first three can hold a `NotLoaded`: a name can stand for a global that is not loaded. That is noted where a call
needs it, and not where the name is bound.

`varPolymorphicReturn` holds the names bound to a call whose callee's final
return type is a `CEcoValue` type variable, or to another such name.

`memberArities` is what `MemberArity.arities` found. It does not depend on the place in the code.

-}
type alias CallEnv =
    { varCallModel : Dict Name (Reads.Read Mono.CallModel)
    , varSourceArity : Dict Name (Reads.Read Int)
    , varBodyStageArities : Dict Name (Reads.Read (List Int))
    , dynamicParams : Set Name
    , varPolymorphicReturn : Set Name
    , memberArities : Reads.MemberTable MemberArity.MemberArity
    }


{-| The call environment with nothing in scope.
-}
emptyCallEnv : Reads.MemberTable MemberArity.MemberArity -> CallEnv
emptyCallEnv memberArities =
    { varCallModel = Dict.empty
    , varSourceArity = Dict.empty
    , varBodyStageArities = Dict.empty
    , dynamicParams = Set.empty
    , varPolymorphicReturn = Set.empty
    , memberArities = memberArities
    }


{-| Returns `known` with the answer for `name`, a local that is being bound. `Absent` takes away what `known` has: that is
about an outer local of the same name.
-}
learn : Name -> Reads.Read a -> Dict Name (Reads.Read a) -> Dict Name (Reads.Read a)
learn name answer known =
    case answer of
        Reads.Known _ ->
            Dict.insert name answer known

        Reads.Absent ->
            Dict.remove name known

        Reads.NotLoaded miss ->
            Dict.insert name (Reads.NotLoaded miss) known


{-| Returns `env` with nothing known of `name`, a local that is being bound by something that does not show what it is: a parameter
or a destructuring.

The inliner keeps the names of a lambda's parameters, so an outer local can have the same name.

-}
forget : Name -> CallEnv -> CallEnv
forget name env =
    if
        Dict.member name env.varCallModel
            || Dict.member name env.varSourceArity
            || Dict.member name env.varBodyStageArities
            || Set.member name env.dynamicParams
            || Set.member name env.varPolymorphicReturn
    then
        { env
            | varCallModel = Dict.remove name env.varCallModel
            , varSourceArity = Dict.remove name env.varSourceArity
            , varBodyStageArities = Dict.remove name env.varBodyStageArities
            , dynamicParams = Set.remove name env.dynamicParams
            , varPolymorphicReturn = Set.remove name env.varPolymorphicReturn
        }

    else
        env


{-| Returns what is known of a local.
-}
ofLocal : Name -> Dict Name (Reads.Read a) -> Reads.Read a
ofLocal name known =
    Maybe.withDefault Reads.Absent (Dict.get name known)


{-| A rewritten expression, or another part of a node, with what was asked for on the way and is not loaded.
-}
type alias Rewritten a =
    ( a, Reads.Notes )


{-| Rewrites each element of a list, and passes the notes on.
-}
each : (a -> Reads.Notes -> Rewritten b) -> List a -> Reads.Notes -> Rewritten (List b)
each f items notes =
    List.foldr
        (\item ( done, acc ) ->
            let
                ( item1, acc1 ) =
                    f item acc
            in
            ( item1 :: done, acc1 )
        )
        ( [], notes )
        items



-- CALLS


{-| Returns a node with a new `CallInfo` on each `MonoCall` in it, if it is a define, a tail function or a port, and
with what was asked for and is not loaded. `callees` has what each specialization shows its callers (`calleeOf`),
and `arities` the arities of the members of lambda sets.

The new `CallInfo` is the one `computeCallInfo` derives, except for the fields
that derivation knows nothing of, which are copied from the call's existing
`CallInfo`. Those are the stamps of AbiCloning (`closureKind`, `captureAbi`,
`fastEvaluator`, `fastEvaluatorSpec`, `fastPapPrefix` and `callbackStamp`) and
`printType`.

A tail function's function-typed parameters are dynamic callees in its body.

-}
annotateNode : Callees -> Reads.MemberTable MemberArity.MemberArity -> Mono.MonoNode -> Reads.Noted Mono.MonoNode
annotateNode callees arities node =
    let
        annotate : CallEnv -> Mono.MonoExpr -> (Mono.MonoExpr -> Mono.MonoNode) -> Reads.Noted Mono.MonoNode
        annotate env expr rebuild =
            let
                ( expr1, notes ) =
                    annotateExprCalls callees env expr Reads.noNotes
            in
            Reads.noted notes (rebuild expr1)

        noNames : CallEnv
        noNames =
            emptyCallEnv arities
    in
    case node of
        Mono.MonoDefine expr tipe ->
            annotate noNames expr (\e -> Mono.MonoDefine e tipe)

        Mono.MonoTailFunc params body tipe ->
            let
                dynamicParams =
                    params
                        |> List.filterMap
                            (\( name, ty ) ->
                                if Mono.isFunctionType ty then
                                    Just name

                                else
                                    Nothing
                            )
                        |> Set.fromList
            in
            annotate { noNames | dynamicParams = dynamicParams } body (\e -> Mono.MonoTailFunc params e tipe)

        Mono.MonoPortIncoming expr tipe ->
            annotate noNames expr (\e -> Mono.MonoPortIncoming e tipe)

        Mono.MonoPortOutgoing expr tipe ->
            annotate noNames expr (\e -> Mono.MonoPortOutgoing e tipe)

        _ ->
            Reads.noted Reads.noNotes node


{-| Returns whether code generation emits this call as a plain direct call and does not
read its fast-dispatch stamp (`Compiler.GenerateMlir.Expr.generateCallByKind`): a
`CallDirectFlat`, or a global or kernel given exactly the arguments of its one stage.

Whether AbiCloning can stamp such a call depends on the callers of the callee, so
the stamp must not stay in the `CallInfo`, which is part of the unit's key.

-}
isPlainDirectCall : Mono.MonoExpr -> Mono.CallInfo -> Bool
isPlainDirectCall func info =
    case info.callKind of
        Mono.CallDirectFlat ->
            True

        Mono.CallDirectKnownSegmentation ->
            info.isSingleStageSaturated
                && (case func of
                        Mono.MonoVarGlobal _ _ _ ->
                            True

                        Mono.MonoVarKernel _ _ _ _ _ ->
                            True

                        _ ->
                            False
                   )

        _ ->
            False


{-| Returns `expr` with each `MonoCall` in it annotated, as `annotateNode`
describes, given what `env` knows of the names in scope. A `let` definition
extends the environment for its body, and a closure's captures with a known
source arity extend it for the closure body. A parameter or a destructured name
hides what is known of an outer local of its name.
-}
annotateExprCalls : Callees -> CallEnv -> Mono.MonoExpr -> Reads.Notes -> Rewritten Mono.MonoExpr
annotateExprCalls callees env expr notes =
    let
        recurse : Mono.MonoExpr -> Reads.Notes -> Rewritten Mono.MonoExpr
        recurse =
            annotateExprCalls callees env

        second : ( k, Mono.MonoExpr ) -> Reads.Notes -> Rewritten ( k, Mono.MonoExpr )
        second ( k, e ) acc =
            Tuple.mapFirst (Tuple.pair k) (recurse e acc)
    in
    case expr of
        Mono.MonoLet def body tipe ->
            let
                ( ( def1, env1 ), notes1 ) =
                    annotateDefCalls callees env def notes

                ( body1, notes2 ) =
                    annotateExprCalls callees env1 body notes1
            in
            ( Mono.MonoLet def1 body1 tipe, notes2 )

        Mono.MonoCall region func args resultType existingCallInfo ->
            let
                ( newFunc, notes1 ) =
                    recurse func notes

                ( newArgs, notes2 ) =
                    each recurse args notes1

                ( derived, notes3 ) =
                    computeCallInfo callees env newFunc newArgs resultType notes2

                callInfo =
                    if isPlainDirectCall newFunc derived then
                        { derived
                            | printType = existingCallInfo.printType
                            , callbackStamp = existingCallInfo.callbackStamp
                        }

                    else
                        { derived
                            | closureKind = existingCallInfo.closureKind
                            , captureAbi = existingCallInfo.captureAbi
                            , fastEvaluator = existingCallInfo.fastEvaluator
                            , fastEvaluatorSpec = existingCallInfo.fastEvaluatorSpec
                            , fastPapPrefix = existingCallInfo.fastPapPrefix
                            , printType = existingCallInfo.printType
                            , callbackStamp = existingCallInfo.callbackStamp
                        }
            in
            ( Mono.MonoCall region newFunc newArgs resultType callInfo, notes3 )

        Mono.MonoCase label scrutinee decider jumps resultType ->
            let
                ( newDecider, notes1 ) =
                    annotateDeciderCalls callees env decider notes

                ( newJumps, notes2 ) =
                    each second jumps notes1
            in
            ( Mono.MonoCase label scrutinee newDecider newJumps resultType, notes2 )

        Mono.MonoIf branches final resultType ->
            let
                branch : ( Mono.MonoExpr, Mono.MonoExpr ) -> Reads.Notes -> Rewritten ( Mono.MonoExpr, Mono.MonoExpr )
                branch ( c, t ) acc =
                    let
                        ( c1, acc1 ) =
                            recurse c acc
                    in
                    Tuple.mapFirst (Tuple.pair c1) (recurse t acc1)

                ( newBranches, notes1 ) =
                    each branch branches notes

                ( newFinal, notes2 ) =
                    recurse final notes1
            in
            ( Mono.MonoIf newBranches newFinal resultType, notes2 )

        Mono.MonoClosure info body closureType ->
            let
                ( newCaptures, notes1 ) =
                    each (\( n, e, t ) acc -> Tuple.mapFirst (\e1 -> ( n, e1, t )) (recurse e acc)) info.captures notes

                envWithCaptures =
                    List.foldl
                        (\( name, captureExpr, _ ) envAcc ->
                            if isLocalNamed name captureExpr then
                                envAcc

                            else
                                let
                                    others =
                                        forget name envAcc
                                in
                                { others | varSourceArity = learn name (sourceArityForExpr callees env captureExpr) others.varSourceArity }
                        )
                        env
                        newCaptures

                inside =
                    List.foldl (\( name, _ ) envAcc -> forget name envAcc) envWithCaptures info.params

                ( newBody, notes2 ) =
                    annotateExprCalls callees inside body notes1
            in
            ( Mono.MonoClosure { info | captures = newCaptures } newBody closureType, notes2 )

        Mono.MonoTailCall name args resultType ->
            Tuple.mapFirst (\args1 -> Mono.MonoTailCall name args1 resultType) (each second args notes)

        Mono.MonoDestruct ((Mono.MonoDestructor name _ _) as destructor) inner resultType ->
            annotateExprCalls callees (forget name env) inner notes
                |> Tuple.mapFirst (\inner1 -> Mono.MonoDestruct destructor inner1 resultType)

        Mono.MonoList region items resultType ->
            Tuple.mapFirst (\items1 -> Mono.MonoList region items1 resultType) (each recurse items notes)

        Mono.MonoRecordCreate fields resultType ->
            Tuple.mapFirst (\fields1 -> Mono.MonoRecordCreate fields1 resultType) (each second fields notes)

        Mono.MonoRecordAccess inner field resultType ->
            Tuple.mapFirst (\inner1 -> Mono.MonoRecordAccess inner1 field resultType) (recurse inner notes)

        Mono.MonoRecordUpdate record updates resultType ->
            let
                ( newRecord, notes1 ) =
                    recurse record notes

                ( newUpdates, notes2 ) =
                    each second updates notes1
            in
            ( Mono.MonoRecordUpdate newRecord newUpdates resultType, notes2 )

        Mono.MonoTupleCreate region elements resultType ->
            case elements of
                Mono.T2 a b ->
                    let
                        ( a1, notes1 ) =
                            recurse a notes

                        ( b1, notes2 ) =
                            recurse b notes1
                    in
                    ( Mono.MonoTupleCreate region (Mono.T2 a1 b1) resultType, notes2 )

                Mono.T3 a b d ->
                    let
                        ( a1, notes1 ) =
                            recurse a notes

                        ( b1, notes2 ) =
                            recurse b notes1

                        ( d1, notes3 ) =
                            recurse d notes2
                    in
                    ( Mono.MonoTupleCreate region (Mono.T3 a1 b1 d1) resultType, notes3 )

        Mono.MonoLiteral _ _ ->
            ( expr, notes )

        Mono.MonoVarLocal _ _ ->
            ( expr, notes )

        Mono.MonoVarGlobal _ _ _ ->
            ( expr, notes )

        Mono.MonoVarKernel _ _ _ _ _ ->
            ( expr, notes )

        Mono.MonoUnit ->
            ( expr, notes )

        Mono.MonoAccessorValue _ _ _ ->
            ( expr, notes )


{-| Tells whether an expression is the local `name`, as the value of a capture is when it keeps its name.
-}
isLocalNamed : Name -> Mono.MonoExpr -> Bool
isLocalNamed name expr =
    case expr of
        Mono.MonoVarLocal n _ ->
            n == name

        _ ->
            False


{-| Returns a `let` definition with its calls annotated, and the environment
for the `let` body.

A plain definition is annotated in `env`, then its name is recorded with
whatever its annotated bound expression shows: call model, source arity,
stages after the first, and polymorphic return. A tail definition's name is
recorded with its parameter count as source arity, and its body is annotated
with that entry in scope.

-}
annotateDefCalls : Callees -> CallEnv -> Mono.MonoDef -> Reads.Notes -> Rewritten ( Mono.MonoDef, CallEnv )
annotateDefCalls callees env def notes =
    case def of
        Mono.MonoDef name bound ->
            let
                ( bound1, notes1 ) =
                    annotateExprCalls callees env bound notes

                env1 : CallEnv
                env1 =
                    { env
                        | varCallModel = learn name (callModelForExpr callees env bound1) env.varCallModel
                        , varSourceArity = learn name (sourceArityForExpr callees env bound1) env.varSourceArity
                        , varBodyStageArities = learn name (closureBodyStageArities callees bound1) env.varBodyStageArities
                    }

                env2 : CallEnv
                env2 =
                    if exprHasPolymorphicReturn env bound1 then
                        { env1
                            | varPolymorphicReturn = Set.insert name env1.varPolymorphicReturn
                            , dynamicParams = Set.remove name env1.dynamicParams
                        }

                    else if Set.member name env1.varPolymorphicReturn || Set.member name env1.dynamicParams then
                        { env1
                            | varPolymorphicReturn = Set.remove name env1.varPolymorphicReturn
                            , dynamicParams = Set.remove name env1.dynamicParams
                        }

                    else
                        env1
            in
            ( ( Mono.MonoDef name bound1, env2 ), notes1 )

        Mono.MonoTailDef name params bound ->
            let
                env1 : CallEnv
                env1 =
                    let
                        others =
                            forget name env
                    in
                    { others | varSourceArity = Dict.insert name (Reads.Known (List.length params)) others.varSourceArity }

                inside =
                    List.foldl (\( param, _ ) envAcc -> forget param envAcc) env1 params
            in
            Tuple.mapFirst (\bound1 -> ( Mono.MonoTailDef name params bound1, env1 ))
                (annotateExprCalls callees inside bound notes)


{-| Returns a decision tree with the calls in its inline leaves annotated.
-}
annotateDeciderCalls : Callees -> CallEnv -> Mono.Decider Mono.MonoChoice -> Reads.Notes -> Rewritten (Mono.Decider Mono.MonoChoice)
annotateDeciderCalls callees env decider notes =
    case decider of
        Mono.Leaf (Mono.Inline expr) ->
            Tuple.mapFirst (Mono.Inline >> Mono.Leaf) (annotateExprCalls callees env expr notes)

        Mono.Leaf (Mono.Jump i) ->
            ( Mono.Leaf (Mono.Jump i), notes )

        Mono.Chain tests success failure ->
            let
                ( success1, notes1 ) =
                    annotateDeciderCalls callees env success notes

                ( failure1, notes2 ) =
                    annotateDeciderCalls callees env failure notes1
            in
            ( Mono.Chain tests success1 failure1, notes2 )

        Mono.FanOut path (NE.Nonempty first rest) fallback ->
            let
                edge : ( a, Mono.Decider Mono.MonoChoice ) -> Reads.Notes -> Rewritten ( a, Mono.Decider Mono.MonoChoice )
                edge ( test, d ) acc =
                    Tuple.mapFirst (Tuple.pair test) (annotateDeciderCalls callees env d acc)

                ( first1, notes1 ) =
                    edge first notes

                ( rest1, notes2 ) =
                    each edge rest notes1

                ( fallback1, notes3 ) =
                    annotateDeciderCalls callees env fallback notes2
            in
            ( Mono.FanOut path (NE.Nonempty first1 rest1) fallback1, notes3 )


{-| Returns the call model of a callee when it can be read from the
expression: `FlattenedExternal` for a kernel, or for a global whose node is an
extern, manager leaf, constructor or enum; `StageCurried` for a closure or any
other global, also one that the program has no node for; the recorded model for a local; `Absent` otherwise.
-}
callModelForExpr : Callees -> CallEnv -> Mono.MonoExpr -> Reads.Read Mono.CallModel
callModelForExpr callees env expr =
    case expr of
        Mono.MonoVarGlobal _ specId _ ->
            case Reads.ofSpec specId callees of
                Reads.Known callee ->
                    Reads.Known callee.model

                Reads.Absent ->
                    Reads.Known Mono.StageCurried

                Reads.NotLoaded miss ->
                    Reads.NotLoaded miss

        Mono.MonoVarKernel _ _ _ _ _ ->
            Reads.Known Mono.FlattenedExternal

        Mono.MonoVarLocal name _ ->
            ofLocal name env.varCallModel

        Mono.MonoClosure _ _ _ ->
            Reads.Known Mono.StageCurried

        _ ->
            Reads.Absent


{-| Returns what `ofCallee` picks of what a specialization shows its callers, where `Nothing` means that its node does
not show it.
-}
shownBy : Callees -> Mono.SpecId -> (Callee -> Maybe a) -> Reads.Read a
shownBy callees specId ofCallee =
    case Reads.ofSpec specId callees of
        Reads.Known callee ->
            Maybe.withDefault Reads.Absent (Maybe.map Reads.Known (ofCallee callee))

        Reads.Absent ->
            Reads.Absent

        Reads.NotLoaded miss ->
            Reads.NotLoaded miss


{-| Returns the parameter count of `expr`, the whole expression of a define or
port node, when it is a closure, and `Nothing` otherwise. After
`Compiler.MonoOpt.WrapCallables` the function-typed defines without a closure are the
CAFs it made.
-}
nodeRootArity : Mono.MonoExpr -> Maybe Int
nodeRootArity expr =
    case expr of
        Mono.MonoClosure closureInfo _ _ ->
            Just (List.length closureInfo.params)

        _ ->
            Nothing


{-| Returns the source arity of a function value when the expression shows
it, or `Absent`.

For a global it comes from the node: a define's or port's closure parameter
count (see `nodeRootArity`), a tail function's parameter count, all the
arguments of an extern or manager leaf, a constructor's field count, and 0 for
an enum. For a kernel it is the number of all its arguments, for a closure its
parameter count, and for a local its recorded entry.

For a call it is the arity left over: the callee's source arity minus the
arguments, while that is positive. A call that uses up the first stage takes
its answer from the callee's later stages as `closureBodyStageArities` reads
them, with any excess arguments consumed stage by stage, and gives `Absent`
when those stages are unknown, rather than a guess from the type. A `let`
gives its body's source arity.

-}
sourceArityForExpr : Callees -> CallEnv -> Mono.MonoExpr -> Reads.Read Int
sourceArityForExpr callees env expr =
    case expr of
        Mono.MonoVarGlobal _ specId _ ->
            shownBy callees specId .rootArity

        Mono.MonoVarKernel _ _ _ _ kernelType ->
            Reads.Known (List.length (Tuple.first (Mono.decomposeFunctionType kernelType)))

        Mono.MonoVarLocal name _ ->
            ofLocal name env.varSourceArity

        Mono.MonoClosure closureInfo _ _ ->
            Reads.Known (List.length closureInfo.params)

        Mono.MonoCall _ func args _ _ ->
            case sourceArityForExpr callees env func of
                Reads.Known sourceArity ->
                    let
                        argCount =
                            List.length args

                        resultArity =
                            sourceArity - argCount
                    in
                    if resultArity > 0 then
                        Reads.Known resultArity

                    else
                        let
                            excessArgs =
                                argCount - sourceArity

                            consumeFromStages excess stages =
                                case stages of
                                    [] ->
                                        Reads.Absent

                                    stage :: rest ->
                                        if excess >= stage then
                                            consumeFromStages (excess - stage) rest

                                        else
                                            Reads.Known (stage - excess)
                        in
                        case closureBodyStageArities callees func of
                            Reads.Known stages ->
                                consumeFromStages excessArgs stages

                            Reads.Absent ->
                                Reads.Absent

                            Reads.NotLoaded miss ->
                                Reads.NotLoaded miss

                Reads.Absent ->
                    Reads.Absent

                Reads.NotLoaded miss ->
                    Reads.NotLoaded miss

        Mono.MonoLet def body _ ->
            sourceArityForExpr callees (extendSourceArityEnv callees env def) body

        _ ->
            Reads.Absent


{-| Returns `env` with the source arity of a `let` definition recorded, as
`annotateDefCalls` records it, without annotating the definition.

`sourceArityForExpr` reads only `varSourceArity`, so this is all it needs.
Calling `annotateDefCalls` instead would annotate the bound expression again
each time, which is exponential in the depth of `let`s nested in bound
position.

-}
extendSourceArityEnv : Callees -> CallEnv -> Mono.MonoDef -> CallEnv
extendSourceArityEnv callees env def =
    case def of
        Mono.MonoDef name bound ->
            { env | varSourceArity = learn name (sourceArityForExpr callees env bound) env.varSourceArity }

        Mono.MonoTailDef name params _ ->
            { env | varSourceArity = Dict.insert name (Reads.Known (List.length params)) env.varSourceArity }


{-| Returns the segmentation of what a callee returns once its first stage is
applied, read from the code that produces it, or `Absent` when that code does
not show it.

For a closure it is the stages of its body's type. For a global it depends on
the node: a tail function's body is the value it returns, so it answers when
that body is a closure (its parameter count followed by the stages of its
body's type) or a `case` or `if` whose branches agree, as below; a define or
port whose expression is a closure looks at the closure's body, and answers
only when that body is a `case` or `if` whose branches agree. A define or port
whose expression is itself a `case` or `if` is read the same way, but the answer
is then the whole segmentation of its value, first stage included. Anything else
gives `Absent`. In particular a tail function whose body is a `case` or `if`
with a tail call or a variable as a branch gives `Absent`, whatever its type
says.

The branches of a `case` or `if`, `case` jumps and inline leaves alike, agree
when each is a closure and all of them have the same segmentation (the closure's
parameter count followed by the stages of its body's type). `Staging.regroupNode`
retypes each closure separately, so branches can disagree. For `expr` that is
itself a closure, branches in its body are not compared.

-}
closureBodyStageArities : Callees -> Mono.MonoExpr -> Reads.Read (List Int)
closureBodyStageArities callees expr =
    case expr of
        Mono.MonoVarGlobal _ specId _ ->
            shownBy callees specId .bodyArities

        Mono.MonoClosure _ body _ ->
            Reads.Known (MonoReturnArity.collectStageArities (Mono.typeOf body))

        _ ->
            Reads.Absent


{-| What the annotation of a call reads of the specialization it calls, by SpecId.
-}
type alias Callees =
    Reads.SpecTable Callee


{-| What a node shows its callers: its call model, its source arity, and the stages
that follow the first in what it returns, as far as each is known. It is a
function of the node alone.
-}
type alias Callee =
    { model : Mono.CallModel
    , rootArity : Maybe Int
    , bodyArities : Maybe (List Int)
    }


{-| Writes what a node shows its callers, each value as another text.
-}
calleeText : Callee -> String
calleeText callee =
    String.join " "
        [ case callee.model of
            Mono.FlattenedExternal ->
                "external"

            Mono.StageCurried ->
                "staged"
        , Maybe.withDefault "-" (Maybe.map String.fromInt callee.rootArity)
        , Maybe.withDefault "-" (Maybe.map (\ns -> "[" ++ String.join "," (List.map String.fromInt ns) ++ "]") callee.bodyArities)
        ]


{-| Returns what a node shows its callers.
-}
calleeOf : Mono.MonoNode -> Callee
calleeOf node =
    { model =
        case node of
            Mono.MonoExtern _ ->
                Mono.FlattenedExternal

            Mono.MonoManagerLeaf _ _ ->
                Mono.FlattenedExternal

            Mono.MonoCtor _ _ _ ->
                Mono.FlattenedExternal

            Mono.MonoEnum _ _ _ _ ->
                Mono.FlattenedExternal

            _ ->
                Mono.StageCurried
    , rootArity =
        case node of
            Mono.MonoDefine expr _ ->
                nodeRootArity expr

            Mono.MonoTailFunc params _ _ ->
                Just (List.length params)

            Mono.MonoExtern monoType ->
                Just (List.length (Tuple.first (Mono.decomposeFunctionType monoType)))

            Mono.MonoManagerLeaf _ monoType ->
                Just (List.length (Tuple.first (Mono.decomposeFunctionType monoType)))

            Mono.MonoCtor _ shape _ ->
                Just (List.length shape.fieldTypes)

            Mono.MonoEnum _ _ _ _ ->
                Just 0

            Mono.MonoPortIncoming expr _ ->
                nodeRootArity expr

            Mono.MonoPortOutgoing expr _ ->
                nodeRootArity expr
    , bodyArities = nodeBodyArities node
    }


{-| Returns the parameter counts of the stages that follow a node's first, read from
the closures its branches return, or `Nothing` when its body is no such branch or
the branches do not agree.
-}
nodeBodyArities : Mono.MonoNode -> Maybe (List Int)
nodeBodyArities =
    let
        getNodeBodyArities : Mono.MonoNode -> Maybe (List Int)
        getNodeBodyArities node =
            case node of
                Mono.MonoDefine innerExpr _ ->
                    getExprBodyArities innerExpr

                Mono.MonoTailFunc _ bodyExpr _ ->
                    -- The body is the value returned, so a closure there counts
                    -- with its own parameters, unlike a define's closure.
                    getReturnedValueArities bodyExpr

                Mono.MonoPortIncoming innerExpr _ ->
                    getExprBodyArities innerExpr

                Mono.MonoPortOutgoing innerExpr _ ->
                    getExprBodyArities innerExpr

                _ ->
                    Nothing

        -- Branches inlined into the decision tree are in Inline leaves, not in the jumps.
        inlineLeaves : Mono.Decider Mono.MonoChoice -> List Mono.MonoExpr -> List Mono.MonoExpr
        inlineLeaves decider acc =
            case decider of
                Mono.Leaf (Mono.Inline inlineExpr) ->
                    inlineExpr :: acc

                Mono.Leaf (Mono.Jump _) ->
                    acc

                Mono.Chain _ yes no ->
                    inlineLeaves no (inlineLeaves yes acc)

                Mono.FanOut _ tests fallback ->
                    inlineLeaves fallback (List.foldl (\( _, d ) a -> inlineLeaves d a) acc (NE.toList tests))

        agreedArities : List Mono.MonoExpr -> Maybe (List Int)
        agreedArities branchExprs =
            case List.map getClosureArityFromExpr branchExprs of
                (Just first) :: rest ->
                    if List.all (\r -> r == Just first) rest then
                        Just first

                    else
                        Nothing

                _ ->
                    Nothing

        getClosureArityFromCase : Mono.Decider Mono.MonoChoice -> List ( Int, Mono.MonoExpr ) -> Maybe (List Int)
        getClosureArityFromCase decider jumps =
            agreedArities (List.map Tuple.second jumps ++ inlineLeaves decider [])

        getClosureArityFromIf : List ( Mono.MonoExpr, Mono.MonoExpr ) -> Mono.MonoExpr -> Maybe (List Int)
        getClosureArityFromIf branches final =
            agreedArities (List.map Tuple.second branches ++ [ final ])

        getExprBodyArities : Mono.MonoExpr -> Maybe (List Int)
        getExprBodyArities e =
            case e of
                Mono.MonoClosure _ body _ ->
                    case body of
                        Mono.MonoCase _ _ decider jumps _ ->
                            getClosureArityFromCase decider jumps

                        Mono.MonoIf branches final _ ->
                            getClosureArityFromIf branches final

                        _ ->
                            Nothing

                Mono.MonoCase _ _ decider jumps _ ->
                    getClosureArityFromCase decider jumps

                Mono.MonoIf branches final _ ->
                    getClosureArityFromIf branches final

                _ ->
                    Nothing

        getReturnedValueArities : Mono.MonoExpr -> Maybe (List Int)
        getReturnedValueArities e =
            case e of
                Mono.MonoClosure _ _ _ ->
                    getClosureArityFromExpr e

                Mono.MonoCase _ _ decider jumps _ ->
                    getClosureArityFromCase decider jumps

                Mono.MonoIf branches final _ ->
                    getClosureArityFromIf branches final

                _ ->
                    Nothing

        getClosureArityFromExpr : Mono.MonoExpr -> Maybe (List Int)
        getClosureArityFromExpr e =
            case e of
                Mono.MonoClosure closureInfo body _ ->
                    Just (List.length closureInfo.params :: MonoReturnArity.collectStageArities (Mono.typeOf body))

                _ ->
                    Nothing
    in
    getNodeBodyArities


{-| Returns whether a callee is a function-typed parameter of the enclosing
tail function.
-}
isDynamicCallee : CallEnv -> Mono.MonoExpr -> Bool
isDynamicCallee env funcExpr =
    case funcExpr of
        Mono.MonoVarLocal name monoType ->
            Set.member name env.dynamicParams && Mono.isFunctionType monoType

        _ ->
            False


{-| Returns whether a `let`-bound expression is to be recorded in
`varPolymorphicReturn`: a call, saturated or not, whose callee's type has a
`CEcoValue` type variable as its final return type, or a local already
recorded.

A call through a recorded name is made with `CallGenericApply`, because the
underlying function's result is a `CEcoValue` while the type at the call site
may say otherwise.

-}
exprHasPolymorphicReturn : CallEnv -> Mono.MonoExpr -> Bool
exprHasPolymorphicReturn env expr =
    let
        hasCEcoValueReturn : Mono.MonoType -> Bool
        hasCEcoValueReturn monoType =
            let
                ( _, finalReturn ) =
                    Mono.decomposeFunctionType monoType
            in
            case finalReturn of
                Mono.MVar _ Mono.CEcoValue ->
                    True

                _ ->
                    False
    in
    case expr of
        Mono.MonoCall _ func _ _ _ ->
            hasCEcoValueReturn (Mono.typeOf func)

        Mono.MonoVarLocal name _ ->
            Set.member name env.varPolymorphicReturn

        _ ->
            False


{-| Returns whether a callee is a local recorded in `varPolymorphicReturn`.
-}
calleeHasPolymorphicReturn : CallEnv -> Mono.MonoExpr -> Bool
calleeHasPolymorphicReturn env funcExpr =
    case funcExpr of
        Mono.MonoVarLocal name _ ->
            Set.member name env.varPolymorphicReturn

        _ ->
            False


{-| Returns `t` after `n` arguments have been applied to it, stopping early at a
type that is not a function.

A function type's layers can each take several arguments
(`MFunction [a, b] (MFunction [c] r)`), so the count is of arguments, not of
layers: a layer whose parameters are all consumed is removed, and a layer that
is only partly consumed keeps its remaining parameters, under its own
annotation.

-}
peelStages : Int -> Mono.MonoType -> Mono.MonoType
peelStages n t =
    if n <= 0 then
        t

    else
        case t of
            Mono.MFunction anno params body ->
                let
                    np =
                        List.length params
                in
                if n >= np then
                    peelStages (n - np) (Hash.value body)

                else
                    Mono.mFunction anno (List.map Hash.value (List.drop n params)) (Hash.value body)

            _ ->
                t


{-| Returns the type of what a callee of type `funcType` returns once it has all
the arguments of its known stages, `totalArgsConsumed` in number, for a call
whose own type is `resultType`. The number does not depend on how many arguments
the call supplies.

It is `funcType` with that many arguments applied (`peelStages`). When that is
still a function but `resultType` is not, it is the final result of the peeled
type instead: `funcType` can have more arguments than the known stages, and then
the peel stops short. A call whose result is itself a function keeps the peeled
type.

-}
saturatingEvaluatorReturnType : Mono.MonoType -> Int -> Mono.MonoType -> Mono.MonoType
saturatingEvaluatorReturnType resultType totalArgsConsumed funcType =
    let
        peeled =
            peelStages totalArgsConsumed funcType
    in
    if Mono.isFunctionType peeled && not (Mono.isFunctionType resultType) then
        Tuple.second (Mono.decomposeFunctionType peeled)

    else
        peeled


{-| Returns the `CallInfo` for a call of `func` with `args`, with the fields that
`annotateNode` copies from the existing one empty.

A `FlattenedExternal` callee gets `CallDirectFlat`, no stages, and `resultType`
as its evaluator return type.

A `StageCurried` callee gets the segmentation of its type as `stageArities`.
`initialRemaining` is its source arity when a producer shows it and 0
otherwise, and the call is single-stage saturated when the arguments exactly
fill a positive `initialRemaining`. `remainingStageArities` comes from
`closureBodyStageArities`, or for a local from its recorded entry, and is
empty when neither knows. The call kind is `CallGenericApply` for a dynamic
callee or one recorded in `varPolymorphicReturn`. Otherwise it is
`CallSegmentationUnknown` when the source arity came from the type, or when
the call passes more arguments than a known positive source arity with no
later stages known, and `CallDirectKnownSegmentation` in the remaining cases.
A call of either of the first two kinds gets the `setArity` that
`MemberArity.setArity` finds for the callee's type.

When something is not loaded it is noted, and the result is not to be used.

-}
computeCallInfo : Callees -> CallEnv -> Mono.MonoExpr -> List Mono.MonoExpr -> Mono.MonoType -> Reads.Notes -> Rewritten Mono.CallInfo
computeCallInfo callees env func args resultType notes =
    let
        missing : Reads.Miss -> Rewritten Mono.CallInfo
        missing miss =
            ( Mono.defaultCallInfo, Reads.note miss notes )

        staged : Maybe Int -> Rewritten Mono.CallInfo
        staged producer =
            case closureBodyStageArities callees func of
                Reads.Known arities ->
                    stagedCallInfo env func args resultType producer arities notes

                Reads.Absent ->
                    case func of
                        Mono.MonoVarLocal name _ ->
                            case ofLocal name env.varBodyStageArities of
                                Reads.Known arities ->
                                    stagedCallInfo env func args resultType producer arities notes

                                Reads.Absent ->
                                    stagedCallInfo env func args resultType producer [] notes

                                Reads.NotLoaded miss ->
                                    missing miss

                        _ ->
                            stagedCallInfo env func args resultType producer [] notes

                Reads.NotLoaded miss ->
                    missing miss

        curried : () -> Rewritten Mono.CallInfo
        curried () =
            case sourceArityForExpr callees env func of
                Reads.Known arity ->
                    staged (Just arity)

                Reads.Absent ->
                    staged Nothing

                Reads.NotLoaded miss ->
                    missing miss
    in
    case callModelForExpr callees env func of
        Reads.Known Mono.FlattenedExternal ->
            ( flattenedCallInfo resultType, notes )

        Reads.Known Mono.StageCurried ->
            curried ()

        Reads.Absent ->
            curried ()

        Reads.NotLoaded miss ->
            missing miss


{-| Returns the `CallInfo` of a call that passes all arguments at once.
-}
flattenedCallInfo : Mono.MonoType -> Mono.CallInfo
flattenedCallInfo resultType =
    { callModel = Mono.FlattenedExternal
    , stageArities = []
    , isSingleStageSaturated = False
    , initialRemaining = 0
    , remainingStageArities = []
    , closureKind = Nothing
    , captureAbi = Nothing
    , fastEvaluator = Nothing
    , fastEvaluatorSpec = Nothing
    , fastPapPrefix = Nothing
    , callKind = Mono.CallDirectFlat
    , evaluatorReturnType = resultType
    , printType = Nothing
    , callbackStamp = Nothing
    , setArity = Nothing
    }


{-| Does what `computeCallInfo` says for a `StageCurried` callee. `producer` is its source arity when it was read from
the code that produces the value. `Nothing` means that no producer is known, as for a function parameter.
`remainingStageArities` has the stages after the first, and is empty when they are not known.
-}
stagedCallInfo : CallEnv -> Mono.MonoExpr -> List Mono.MonoExpr -> Mono.MonoType -> Maybe Int -> List Int -> Reads.Notes -> Rewritten Mono.CallInfo
stagedCallInfo env func args resultType producer remainingStageArities notes =
    let
        funcType : Mono.MonoType
        funcType =
            Mono.typeOf func

        stageAritiesFull : List Int
        stageAritiesFull =
            MonoReturnArity.collectStageArities funcType

        -- When positive, it must equal the arity the callee value still has.
        sourceArity : Int
        sourceArity =
            Maybe.withDefault 0 producer

        argCount : Int
        argCount =
            List.length args

        isSingleStageSaturated : Bool
        isSingleStageSaturated =
            argCount == sourceArity && sourceArity > 0

        hasUnknownExcessArgs : Bool
        hasUnknownExcessArgs =
            argCount > sourceArity && List.isEmpty remainingStageArities && sourceArity > 0

        callKind : Mono.CallKind
        callKind =
            if isDynamicCallee env func || calleeHasPolymorphicReturn env func then
                Mono.CallGenericApply

            else if producer == Nothing || hasUnknownExcessArgs then
                Mono.CallSegmentationUnknown

            else
                Mono.CallDirectKnownSegmentation

        -- Arguments, not stages: a curried type such as
        -- MFunction [Int] (MFunction [Int] Int) can belong to a closure staged [2].
        totalArgsConsumed : Int
        totalArgsConsumed =
            sourceArity + List.sum remainingStageArities

        agreed : Reads.Read Int
        agreed =
            case callKind of
                Mono.CallSegmentationUnknown ->
                    MemberArity.setArity env.memberArities funcType

                Mono.CallGenericApply ->
                    MemberArity.setArity env.memberArities funcType

                _ ->
                    Reads.Absent

        ( setArity, notes1 ) =
            case agreed of
                Reads.Known arity ->
                    ( Just arity, notes )

                Reads.Absent ->
                    ( Nothing, notes )

                Reads.NotLoaded miss ->
                    ( Nothing, Reads.note miss notes )
    in
    ( { callModel = Mono.StageCurried
      , stageArities = stageAritiesFull
      , isSingleStageSaturated = isSingleStageSaturated
      , initialRemaining = sourceArity
      , remainingStageArities = remainingStageArities
      , closureKind = Nothing
      , captureAbi = Nothing
      , fastEvaluator = Nothing
      , fastEvaluatorSpec = Nothing
      , fastPapPrefix = Nothing
      , callKind = callKind
      , evaluatorReturnType = saturatingEvaluatorReturnType resultType totalArgsConsumed funcType
      , printType = Nothing
      , callbackStamp = Nothing
      , setArity = setArity
      }
    , notes1
    )
