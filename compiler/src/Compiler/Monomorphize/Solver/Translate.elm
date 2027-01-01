module Compiler.Monomorphize.Solver.Translate exposing
    ( translate
    , demandUnifyRoot, enumNode, specializeCtorViaScheme, specializeCycle, specializePort, stampSelfSpine, recordPort
    )

{-| The solver engine monomorphizes a program one specialization at a time, and
this module turns one definition, demanded at one MonoType, into its
monomorphized node.

A _demand_ is the MonoType a specialization of a global is requested at. The
engine gives each work item a union-find store of its own (see
`Compiler.Monomorphize.Solver.Store` for loads, unification and read-back), in
which type variables are resolved. The definition's annotation is unified with
the demand first (`demandUnifyRoot`), so the annotation's type variables, which
the body shares through the item's memo, take on the demanded types. Each
expression is then translated (`translate`), and a reference to a global demands
a spec of that global at the type this use needs.

A node's type normally comes from classifying its canonical type, which reads
the store for the type variables the item has bound. Before a child is
translated, its type is _connected_ to the type its context gives it: the two
are unified, best effort, so the child sees what the context already knows.
List elements, tuple slots, record fields, branches of an `if` or `case`, the
bodies of `let` and destructuring, and tail-call arguments are connected this
way. A call translated in full (`translateGlobalCallSlow`) unifies the callee's
freshly instantiated type with its arguments and with the call's type before
translating the arguments, which is how a demand reaches a local's uses. An
unbound root or a missing constructor field aborts the build
(`Engine.crashFailure`).

A `let` that binds a function, or a value with functions inside it and a free
type variable, is specialized once per type it is used at (or translated once
under its own name when it is never used). The `let` body is translated first,
each use recording its type, and each recorded type gets its own copy of the
definition (`f`, `f$1`, ...), translated at that type in a scratch store. A
`let` that binds a value of unresolved `number` type is translated first, under
its own name, and the other types its uses record then get copies `n$v1`, ... .
A local tail-recursive function is also translated after the body: once under
its own name when it is used at one type or none, and once per type otherwise.

Under lambda-set specialization (LSS, `env.lss.enabled`) an arrow loaded into the
store also has a slot for a _lambda set_: the _members_ that can reach it, each
member an id for one function value. This module writes the members it can see. A
lambda gets its own member on the first arrows of its type, one per parameter,
but a definition's own lambda on the first arrow only, with `p|` members below. A
reference to a global or constructor gets a `g|` or `c|` member on its head
arrow, or a `k|` member when the global is an alias of a kernel. An accessor can
get an `a|` member there when it is a call's argument. A partial application of a
global gets a `p|` member, never the global's own, since it is the global with some
arguments already bound. A kernel's sets are poisoned (made ⊤, meaning anything
may reach them) unless `KernelSetFacts` says otherwise. Where the type of a
list, `if` or `case` is taken from its translated children, their sets are
joined, because one child's set is a claim the others can falsify.

Lambda sets make _devirtualization_ possible: an indirect call through a local
variable whose set has exactly one member, standing for a constructor, a global
function or a kernel registered for it, can become a direct call when the call
supplies the number of arguments that target takes (`devirtDirectTarget`). A use
translated later could still add functions at the arrows a value's users supply,
so a complete set on such an arrow is replaced by ⊤ in the type of a reference,
for example (`Engine.widenConsumed`).

Some of the code is a census: it counts how members were written and read, for
the report that `lss.report` turns on.

@docs translate
@docs demandUnifyRoot, enumNode, specializeCtorViaScheme, specializeCycle, specializePort, stampSelfSpine, recordPort

-}

import Array
import Compiler.Core.Annotation as A
import Compiler.Core.Id as Id
import Compiler.Core.Index as Index
import Compiler.Core.Name as Name exposing (Name)
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.DecisionTree.TypedPath as TypedPath
import Compiler.IR.Kernel.Abi as KernelAbiFacts
import Compiler.IR.Kernel.Facts as KernelFacts
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Closure as Closure
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.Traverse as MonoTraverse
import Compiler.IR.Source.Shader as Shader
import Compiler.IR.Typed.FreeLocals as FreeLocals
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.TypeVars as Vars
import Compiler.Monomorphize.Analysis as Analysis
import Compiler.Monomorphize.KernelAbi as KernelAbi
import Compiler.Monomorphize.LambdaFacts as LambdaFacts
import Compiler.Monomorphize.ResolveAccessorValues as ResolveAccessorValues
import Compiler.Monomorphize.Solver.Engine as Engine exposing (Failure(..), Step)
import Compiler.Monomorphize.Solver.KernelSetFacts as KernelSetFacts
import Compiler.Monomorphize.Solver.LssInfer as LssInfer
import Compiler.Monomorphize.Solver.MonoKeys as MonoKeys
import Compiler.Monomorphize.Solver.PolymorphicRecursion as PolymorphicRecursion
import Compiler.Monomorphize.Solver.Store as Store
import Compiler.Monomorphize.Solver.Zonk as Zonk
import Compiler.Monomorphize.State as State
import Compiler.Monomorphize.TypeSubst as TypeSubst
import Compiler.Type.UnionFind as UF
import Data.Graph as Graph
import Data.Map as DMap
import Data.NonEmptyList as NE
import Data.Set as EverySet
import Dict
import Hash exposing (Hashed)
import Kv exposing (Kv)
import Maybe.Extra as Maybe
import Set
import System.Crash


{-| Returns the MonoType of `canType` as `Store.classifyDirect` reads it: the
arrows of `canType` itself are ⊤ labelled `topKind`, and those inside a type
variable the item has bound keep the sets the store has for them.

The label is one of the `Mono.tkClass*` provenance codes and says which kind of
expression was being classified.

-}
classifyAs : Int -> Can.Type TypeIds.MVarId -> Engine.S -> ( Mono.MonoType, Engine.S )
classifyAs topKind canType s =
    Store.classifyDirect topKind canType s


{-| Unifies a definition's annotation, loaded through the item memo, with a
demanded MonoType, so that the annotation's type variables, which the body
shares, become the demand's types. A mismatch aborts the build
(`Store.unifyStrictS`).
-}
demandUnify : Can.Type TypeIds.MVarId -> Mono.MonoType -> Engine.S -> Engine.S
demandUnify annCanType demand s0 =
    Tuple.second (demandUnifyVar annCanType demand s0)


{-| Does what `demandUnify` does and also returns the variable the annotation
was loaded as.

The variable is returned because its arrows hold the demand's lambda sets.
Another occurrence of the type, such as the type of the definition's body, shares
its type variables through the memo when loaded, but can have arrows of its own.

-}
demandUnifyVar : Can.Type TypeIds.MVarId -> Mono.MonoType -> Engine.S -> ( Vars.Variable, Engine.S )
demandUnifyVar annCanType demand s0 =
    case Store.loadTypeS annCanType s0 of
        ( annVar, s1 ) ->
            case Store.monoTypeToVarS demand s1 of
                ( demandVar, s2 ) ->
                    ( annVar
                    , Store.unifyStrictS
                        (\() -> "demandUnify " ++ canKind annCanType ++ " vs " ++ Mono.monoTypeToDebugString demand)
                        annVar
                        demandVar
                        s2
                    )


{-| Seeds a definition's annotation with its demand before the body is
translated, as `demandUnify` does.

With lambda-set specialization (LSS) on and a body that is syntactically a
lambda, the seeded annotation variable is also kept in the item state
(`lssRootAnn`) so that the body's own lambda takes its type from it rather than
from a fresh load. With LSS and the `lss.qCensus` setting on, the variable is
also kept for that census (`qSigRoot`), whatever the body.

-}
demandUnifyRoot : Can.Type TypeIds.MVarId -> Mono.MonoType -> TOpt.Expr TypeIds.MVarId -> Engine.S -> Engine.S
demandUnifyRoot annCanType demand expr s0 =
    case demandUnifyVar annCanType demand (encloses annCanType s0) of
        ( annVar, s1 ) ->
            let
                -- Not limited to lambdas: a value such as `fns = [ incr, decr ]` has arrows too.
                sQ =
                    if s1.env.lss.enabled && s1.env.lss.qCensus then
                        let
                            auxQ =
                                s1.itemAux
                        in
                        { s1 | itemAux = { auxQ | qSigRoot = Just annVar } }

                    else
                        s1
            in
            if sQ.env.lss.enabled && exprIsLambda expr then
                let
                    aux1 =
                        sQ.itemAux
                in
                { sQ | itemAux = { aux1 | lssRootAnn = Just ( annCanType, annVar ) } }

            else
                sQ


{-| Tells whether an expression is a lambda literal.
-}
exprIsLambda : TOpt.Expr TypeIds.MVarId -> Bool
exprIsLambda expr =
    case expr of
        TOpt.Function _ _ _ _ ->
            True

        TOpt.TrackedFunction _ _ _ _ ->
            True

        _ ->
            False


{-| Connects a child expression's canonical type to the type its context
gives it: both are loaded through the item memo and unified, so the child's
type variables take on what the context already knows before the child is
translated.

The unification is best effort and never fails the build; a mismatch leaves
the variables as they were. When both types are ground and contain no arrow the
step is skipped, because the loads would bind no type variable and mint no set
slot.

-}
connectTypes : Can.Type TypeIds.MVarId -> Can.Type TypeIds.MVarId -> Engine.S -> Engine.S
connectTypes childCan parentCan s0 =
    if Store.groundNoArrowWith s0.monoMemo.aliasMemo childCan && Store.groundNoArrowWith s0.monoMemo.aliasMemo parentCan then
        s0

    else
        let
            ( parentVar, s1 ) =
                Store.loadTypeS parentCan s0

            ( childVar, s2 ) =
                Store.loadTypeS childCan s1
        in
        unifyBestEffortS childVar parentVar s2


{-| Connects each argument of a tail call with the parameter in the same
position, as `connectTypes` does. The parameters are those of the current loop
frame (`withLoopFrame`), the function the tail call jumps back to. With no frame
nothing is connected.
-}
connectTailCallArgs : List ( Name, TOpt.Expr TypeIds.MVarId ) -> Engine.S -> Engine.S
connectTailCallArgs args s0 =
    case s0.itemAux.loopParams of
        Nothing ->
            s0

        Just params ->
            List.foldl (\( pCan, ( _, argExpr ) ) sx -> connectTypes (TOpt.typeOf argExpr) pCan sx)
                s0
                (List.map2 Tuple.pair params args)


{-| Runs a step with the parameter types of a tail-recursive function as the
current loop frame, so that tail calls inside it can be connected to those
parameters (`connectTailCallArgs`). The enclosing frame is restored afterwards.
-}
withLoopFrame : List ( A.Located Name, Can.Type TypeIds.MVarId ) -> Step a -> Step a
withLoopFrame typedArgs step s0 =
    let
        aux0 =
            s0.itemAux
    in
    case step { s0 | itemAux = { aux0 | loopParams = Just (List.map Tuple.second typedArgs) } } of
        ( a, s1 ) ->
            let
                aux1 =
                    s1.itemAux
            in
            ( a, { s1 | itemAux = { aux1 | loopParams = s0.itemAux.loopParams } } )


{-| With LSS on, makes ⊤ the lambda sets of each parameter of the
tail-recursive function `name` that one of its tail calls passes something
other than the parameter itself. `funcVar` is the function's type variable, the
one its parameter types are read back from; the parameters are its first
arrows, in order. Runs before those types are read for the loop body.

A tail call is a jump back to the top of the loop, so what it passes reaches the
parameter's uses in the whole body, including those translated before the tail
call is reached. The parameter types are read once, from the definition's
demand, before the body is translated (`specializeCycleFuncDef`,
`translateTailDefSingle`, `retranslateTailAtInstance`), so a member that only a
tail call brings would be missing from them: a call through the parameter could
be devirtualized to the one function the loop was entered with, and the
functions the tail calls pass would never run. ⊤ is always sound. A parameter
that every tail call passes on unchanged keeps its sets.

-}
poisonTailCallChangedParams : Name -> List ( A.Located Name, Can.Type TypeIds.MVarId ) -> TOpt.Expr TypeIds.MVarId -> Vars.Variable -> Engine.S -> Engine.S
poisonTailCallChangedParams name typedArgs body funcVar s0 =
    if not s0.env.lss.enabled then
        s0

    else
        let
            changed =
                tailCallChangedParams name body Set.empty
        in
        if Set.isEmpty changed then
            s0

        else
            poisonChangedParamsGo changed (List.map (\( locName, _ ) -> A.toValue locName) typedArgs) funcVar s0


{-| Walks `funcVar`'s arrows alongside the parameter names, poisoning the
parameter of each arrow whose name is in `changed`. Stops where the arrows run
out.
-}
poisonChangedParamsGo : Set.Set Name -> List Name -> Vars.Variable -> Engine.S -> Engine.S
poisonChangedParamsGo changed names funcVar s0 =
    case names of
        [] ->
            s0

        paramName :: rest ->
            case Engine.liftIO (UF.get funcVar) s0 of
                ( desc, s1 ) ->
                    case Store.arrowParts desc.content of
                        Just ( pVar, resultVar ) ->
                            poisonChangedParamsGo changed
                                rest
                                resultVar
                                (if Set.member paramName changed then
                                    Store.poisonArrowSets pVar s1

                                 else
                                    s1
                                )

                        Nothing ->
                            s1


{-| Does what `poisonTailCallChangedParams` does when `maybeFuncVar` holds the
function's type variable, and nothing otherwise.
-}
poisonTailCallChangedMaybe : Name -> List ( A.Located Name, Can.Type TypeIds.MVarId ) -> TOpt.Expr TypeIds.MVarId -> Maybe Vars.Variable -> Engine.S -> Engine.S
poisonTailCallChangedMaybe name typedArgs body maybeFuncVar s0 =
    case maybeFuncVar of
        Just funcVar ->
            poisonTailCallChangedParams name typedArgs body funcVar s0

        Nothing ->
            s0


{-| Returns `acc` with the name of every parameter that a tail call of `name`
in `expr` passes something other than the parameter itself.
-}
tailCallChangedParams : Name -> TOpt.Expr TypeIds.MVarId -> Set.Set Name -> Set.Set Name
tailCallChangedParams name expr acc =
    let
        acc1 =
            case expr of
                TOpt.TailCall callee args _ ->
                    if callee == name then
                        List.foldl
                            (\( paramName, arg ) a ->
                                if passesParamItself paramName arg then
                                    a

                                else
                                    Set.insert paramName a
                            )
                            acc
                            args

                    else
                        acc

                _ ->
                    acc
    in
    List.foldl (tailCallChangedParams name) acc1 (FreeLocals.children expr)


{-| Tells whether a tail call's argument for the parameter `paramName` is that
parameter itself, passed on unchanged.
-}
passesParamItself : Name -> TOpt.Expr TypeIds.MVarId -> Bool
passesParamItself paramName arg =
    case arg of
        TOpt.VarLocal n _ ->
            n == paramName

        TOpt.TrackedVarLocal _ n _ ->
            n == paramName

        _ ->
            False


{-| Returns the element type of a canonical `List a`, looking through filled
aliases.
-}
listElemCanType : Can.Type TypeIds.MVarId -> Maybe (Can.Type TypeIds.MVarId)
listElemCanType t =
    case t of
        Can.TType _ "List" [ elem ] ->
            Just elem

        Can.TAlias _ _ _ (Can.Filled inner) ->
            listElemCanType inner

        _ ->
            Nothing


{-| Returns the slot types of a canonical tuple, looking through filled aliases.
-}
tupleSlotCanTypes : Can.Type TypeIds.MVarId -> Maybe (List (Can.Type TypeIds.MVarId))
tupleSlotCanTypes t =
    case t of
        Can.TTuple a b rest ->
            Just (a :: b :: Maybe.toList rest)

        Can.TAlias _ _ _ (Can.Filled inner) ->
            tupleSlotCanTypes inner

        _ ->
            Nothing


{-| Connects each field expression of a record literal to the record type's
field of the same name (looking through filled aliases), as `connectTypes`
does. Fields the type does not name are skipped.
-}
connectRecordFields : List ( Name, TOpt.Expr TypeIds.MVarId ) -> Can.Type TypeIds.MVarId -> Engine.S -> Engine.S
connectRecordFields fieldExprs recordCanType s0 =
    case recordFieldCanTypes recordCanType of
        Just fieldCans ->
            List.foldl
                (\( name, fieldExpr ) sa ->
                    case Dict.get name fieldCans of
                        Just fieldCan ->
                            connectTypes (TOpt.typeOf fieldExpr) fieldCan sa

                        Nothing ->
                            sa
                )
                s0
                fieldExprs

        Nothing ->
            s0


{-| Returns the field types of a canonical record type, looking through
filled aliases.
-}
recordFieldCanTypes : Can.Type TypeIds.MVarId -> Maybe (Dict.Dict Name (Can.Type TypeIds.MVarId))
recordFieldCanTypes t =
    case t of
        Can.TRecord fields _ ->
            Just (Dict.map (\_ (Can.FieldType _ ft) -> ft) fields)

        Can.TAlias _ _ _ (Can.Filled inner) ->
            recordFieldCanTypes inner

        _ ->
            Nothing


{-| Returns the type of one field of a canonical record type, looking through
filled aliases, without building the whole field map.
-}
recordFieldCanType : Name -> Can.Type TypeIds.MVarId -> Maybe (Can.Type TypeIds.MVarId)
recordFieldCanType f t =
    case t of
        Can.TRecord fields _ ->
            Dict.get f fields |> Maybe.map (\(Can.FieldType _ ft) -> ft)

        Can.TAlias _ _ _ (Can.Filled inner) ->
            recordFieldCanType f inner

        _ ->
            Nothing


{-| Translates one TypedOptimized expression into a monomorphized expression, as
part of the current work item.
-}
translate : TOpt.Expr TypeIds.MVarId -> Step Mono.MonoExpr
translate expr s0 =
    case translateDispatch expr s0 of
        ( monoExpr, s1 ) ->
            ( monoExpr, censusProducer expr s1 )


{-| Counts `expr` in the census under `inj|` and its producer form
(`producerKey`), when `lss.report` and LSS are on and the expression's type is
a function (its head is an arrow). Otherwise returns the state unchanged.

It reads signature triviality only from the memo, never computing a signature,
because computing one here would change the order in which member ids are
minted.

-}
censusProducer : TOpt.Expr TypeIds.MVarId -> Engine.S -> Engine.S
censusProducer expr s =
    if not (s.env.lss.report && s.env.lss.enabled && headIsArrow (TOpt.typeOf expr)) then
        s

    else
        Engine.bumpArgFlowCensus ("inj|" ++ producerKey expr s) s


{-| Tells whether a canonical type is a function type at its head, looking
through aliases. Unlike `canTypeHasArrow`, an arrow nested inside the type
does not count.
-}
headIsArrow : Can.Type TypeIds.MVarId -> Bool
headIsArrow t =
    case t of
        Can.TLambda _ _ _ ->
            True

        Can.TAlias _ _ _ (Can.Filled real) ->
            headIsArrow real

        Can.TAlias _ _ _ (Can.Holey real) ->
            headIsArrow real

        _ ->
            False


{-| Returns the census label for the form of expression that produces a
function value: a lambda, a reference, a kernel, a local, a call (labelled by
`censusCallKey`), a branch, a let, an accessor, a field read, or other.
-}
producerKey : TOpt.Expr TypeIds.MVarId -> Engine.S -> String
producerKey expr s =
    case expr of
        TOpt.Function _ _ _ _ ->
            "lambda"

        TOpt.TrackedFunction _ _ _ _ ->
            "lambda"

        TOpt.VarGlobal _ _ _ ->
            "ref"

        TOpt.VarEnum _ _ _ _ ->
            "ref"

        TOpt.VarBox _ _ _ ->
            "ref"

        TOpt.VarCycle _ _ _ _ ->
            "ref"

        TOpt.VarKernel _ _ _ _ _ ->
            "kernel"

        TOpt.VarLocal _ _ ->
            "local"

        TOpt.TrackedVarLocal _ _ _ ->
            "local"

        TOpt.Call _ func args _ ->
            censusCallKey func (List.length args) s

        TOpt.If _ _ _ ->
            "branch"

        TOpt.Case _ _ _ _ _ ->
            "branch"

        TOpt.Let _ _ _ _ ->
            "let"

        TOpt.Destruct _ _ _ ->
            "let"

        TOpt.Accessor _ _ _ ->
            "accessor"

        TOpt.Access _ _ _ _ ->
            "read"

        _ ->
            "other"


{-| Returns the census label for a call that supplies `supplied` arguments.

For a known global callee it is `papKnown|d<k>` when the call leaves `k` of its
declared parameters unsupplied, and otherwise names whether the callee's
memoized signature is trivial, non-trivial or not yet computed. A kernel callee
and any other callee get one label each.

-}
censusCallKey : TOpt.Expr TypeIds.MVarId -> Int -> Engine.S -> String
censusCallKey func supplied s =
    case censusCallGlobal func of
        Just g ->
            let
                declared =
                    LssInfer.declaredArityOf g s
            in
            if declared > supplied then
                "papKnown|d" ++ String.fromInt (declared - supplied)

            else
                case Engine.memoizedSignatureTrivial g s of
                    Just True ->
                        "callResult|trivial"

                    Just False ->
                        "callResult|nontrivial"

                    Nothing ->
                        "callResult|unmemoized"

        Nothing ->
            case func of
                TOpt.VarKernel _ _ _ _ _ ->
                    "callKernel"

                _ ->
                    "callUnknownCallee"


{-| Returns the global a callee expression names, for a global, enum, box or
cycle reference.
-}
censusCallGlobal : TOpt.Expr TypeIds.MVarId -> Maybe TOpt.Global
censusCallGlobal func =
    case func of
        TOpt.VarGlobal _ g _ ->
            Just g

        TOpt.VarEnum _ g _ _ ->
            Just g

        TOpt.VarBox _ g _ ->
            Just g

        TOpt.VarCycle _ home name _ ->
            Just (TOpt.Global home name)

        _ ->
            Nothing


{-| Translates one expression by its form; `translate` adds the census on top.

A tuple or record literal takes its type from its translated parts. The type of
a list, `if` or `case` is classified from its canonical type, and where that
leaves type variables it is taken from the translated children instead, if there
are any, with their lambda sets joined (`joinBranchTypes`), because one child's
set is a claim that the others can falsify. With LSS on, a non-empty list whose
classified type has no type variable is still given its elements' joined sets.
A `TOpt.Shader` becomes a call of the kernel `Elm.Kernel.WebGL.shader`
(`shaderKernelCall`).

-}
translateDispatch : TOpt.Expr TypeIds.MVarId -> Step Mono.MonoExpr
translateDispatch expr s0 =
    case expr of
        TOpt.Bool _ v _ ->
            ( Mono.MonoLiteral (Mono.LBool v) Mono.MBool, s0 )

        TOpt.Chr _ v _ ->
            ( Mono.MonoLiteral (Mono.LChar v) Mono.MChar, s0 )

        TOpt.Str _ v _ ->
            ( Mono.MonoLiteral (Mono.LStr v) Mono.MString, s0 )

        TOpt.Int region v wide meta ->
            -- An integer literal at Float is its exact value, not toFloat of its wrapped Int (Can.WideInt).
            case classifyAs Mono.tkClassLit meta.tipe s0 of
                ( monoType, s1 ) ->
                    ( case monoType of
                        Mono.MFloat ->
                            Mono.MonoLiteral (Mono.LFloat (Can.intLiteralAsFloat v wide)) monoType

                        _ ->
                            if Can.intLiteralIsExact wide then
                                Mono.MonoLiteral (Mono.LInt v) monoType

                            else
                                System.Crash.crash (Can.inexactIntLiteralMessage region)
                    , s1
                    )

        TOpt.Float _ v meta ->
            case classifyAs Mono.tkClassLit meta.tipe s0 of
                ( monoType, s1 ) ->
                    ( Mono.MonoLiteral (Mono.LFloat v) monoType, s1 )

        TOpt.VarLocal name meta ->
            case Engine.localVarInfo name s0 of
                ( ( isLM, isNM, maybeBound ), s1 ) ->
                    if isLM then
                        -- A let-bound function: record this use's type and name its binding (f, f$1, ...).
                        case classifyAs Mono.tkClassLocal meta.tipe s1 of
                            ( resolvedType, s2 ) ->
                                case Engine.recordLocalInstance name resolvedType s2 of
                                    ( ( freshName, instType, ord ), s3 ) ->
                                        ( Mono.MonoVarLocal freshName instType, publishLocalMultiUse name ord meta.tipe s3 )

                    else if isNM then
                        -- A let-bound number: record this use's type and name its binding (n, n$v1, ...).
                        case classifyAs Mono.tkClassLocal meta.tipe s1 of
                            ( resolvedType, s2 ) ->
                                case Engine.recordNumberInstance name resolvedType s2 of
                                    ( ( freshName, instType ), s3 ) ->
                                        ( Mono.MonoVarLocal freshName instType, s3 )

                    else
                        -- The type bound by the enclosing let, lambda or destructor can be more concrete than the meta.
                        case maybeBound of
                            Just boundType ->
                                ( Mono.MonoVarLocal name boundType, publishType meta.tipe boundType s1 )

                            Nothing ->
                                case classifyAs Mono.tkClassLocal meta.tipe s1 of
                                    ( monoType, s2 ) ->
                                        ( Mono.MonoVarLocal name monoType, publishSelfUse name meta.tipe s2 )

        TOpt.TrackedVarLocal _ name meta ->
            translate (TOpt.VarLocal name meta) s0

        TOpt.VarGlobal region global meta ->
            translateVarRef expr region global meta.tipe s0

        TOpt.VarEnum region global _ meta ->
            translateVarRef expr region global meta.tipe s0

        TOpt.VarBox region global meta ->
            translateVarRef expr region global meta.tipe s0

        TOpt.VarCycle region canonical name meta ->
            translateVarRef expr region (TOpt.Global canonical name) meta.tipe s0

        TOpt.VarKernel region kernelPrefix home name meta ->
            case deriveKernelAbiTypeRef ( kernelPrefix, home, name ) meta.tipe s0 of
                ( funcMonoType, s1 ) ->
                    ( Mono.MonoVarKernel region kernelPrefix home name (checkKernelValueAbi home name funcMonoType meta.tipe s1), publishRef expr meta.tipe s1 )

        TOpt.VarDebug region name _ _ meta ->
            case deriveKernelAbiTypeRef ( "Elm", "Debug", name ) meta.tipe s0 of
                ( funcMonoType, s1 ) ->
                    ( Mono.MonoVarKernel region "Elm" "Debug" name (checkKernelValueAbi "Debug" name funcMonoType meta.tipe s1), publishRef expr meta.tipe s1 )

        TOpt.List region exprs meta ->
            let
                connectElems sa =
                    case listElemCanType meta.tipe of
                        Just elemCan ->
                            List.foldl (\e sb -> connectTypes (TOpt.typeOf e) elemCan sb) sa exprs

                        Nothing ->
                            -- A literal's solved type is a `List` once aliases are unwrapped.
                            sa
            in
            case connectElems s0 of
                s1 ->
                    case classifyAs Mono.tkClassMisc meta.tipe s1 of
                        ( monoType0, s2 ) ->
                            case Engine.traverse translate exprs s2 of
                                ( monoExprs, s3 ) ->
                                    let
                                        joinElems =
                                            s3.env.lss.enabled

                                        -- The first element's lambda sets alone could be falsified by the others.
                                        joinedElem first rest =
                                            if joinElems then
                                                List.foldl (\e acc -> joinBranchTypes acc (Mono.typeOf e)) (Mono.typeOf first) rest

                                            else
                                                Mono.typeOf first

                                        ( monoType, s3b ) =
                                            if Mono.containsAnyMVar monoType0 then
                                                case monoExprs of
                                                    first :: rest ->
                                                        Engine.consS (Mono.mList (joinedElem first rest)) s3

                                                    [] ->
                                                        ( monoType0, s3 )

                                            else
                                                case monoExprs of
                                                    first :: rest ->
                                                        if joinElems then
                                                            Engine.consS (Mono.overlayAnnotations monoType0 (Mono.mList (joinedElem first rest))) s3

                                                        else
                                                            ( monoType0, s3 )

                                                    [] ->
                                                        ( monoType0, s3 )
                                    in
                                    ( Mono.MonoList region monoExprs monoType, s3b )

        TOpt.Call region func args meta ->
            translateCall region func args meta.tipe s0

        TOpt.If branches final meta ->
            -- Each condition is translated before its branch value is connected to the If's type,
            -- so a shared number variable used in the condition keeps its earlier type there.
            case classifyAs Mono.tkClassIf meta.tipe s0 of
                ( monoType0, s1 ) ->
                    case Engine.traverse (translateIfBranch meta.tipe) branches s1 of
                        ( monoBranches, s2 ) ->
                            case connectTypes (TOpt.typeOf final) meta.tipe s2 of
                                s3 ->
                                    case translate final s3 of
                                        ( monoFinal, s4 ) ->
                                            let
                                                monoType =
                                                    if Mono.containsAnyMVar monoType0 then
                                                        List.foldl (\( _, b ) acc -> joinBranchTypes acc (Mono.typeOf b))
                                                            (Mono.typeOf monoFinal)
                                                            monoBranches

                                                    else
                                                        monoType0
                                            in
                                            ( Mono.MonoIf monoBranches monoFinal monoType, s4 )

        TOpt.TailCall name args meta ->
            -- The arguments' types are otherwise unconnected to the loop parameters' types.
            case connectTailCallArgs args s0 of
                s0c ->
                    case classifyAs Mono.tkClassMisc meta.tipe s0c of
                        ( monoType, s1 ) ->
                            case
                                Engine.traverse
                                    (\( argName, argExpr ) sx ->
                                        case translate argExpr sx of
                                            ( me, sx1 ) ->
                                                ( ( argName, me ), sx1 )
                                    )
                                    args
                                    s1
                            of
                                ( monoArgs, s2 ) ->
                                    ( Mono.MonoTailCall name monoArgs monoType, s2 )

        TOpt.Unit _ ->
            ( Mono.MonoUnit, s0 )

        TOpt.Tuple region a b rest meta ->
            let
                connectSlots sa =
                    case tupleSlotCanTypes meta.tipe of
                        Just slotCans ->
                            List.foldl (\( e, slotCan ) sb -> connectTypes (TOpt.typeOf e) slotCan sb)
                                sa
                                (List.map2 Tuple.pair (a :: b :: Maybe.toList rest) slotCans)

                        Nothing ->
                            sa
            in
            case connectSlots s0 of
                s1 ->
                    case Mono.tupleMapAccum translate s1 (Mono.tupleOf a b rest) of
                        ( allExprs, s4 ) ->
                            let
                                ( tupleType, s5 ) =
                                    Engine.consS (Mono.mTuple (Mono.tupleMap Mono.typeOf allExprs)) s4
                            in
                            ( Mono.MonoTupleCreate region allExprs tupleType, s5 )

        TOpt.Record fields meta ->
            case connectRecordFields (Dict.toList fields) meta.tipe s0 of
                s1 ->
                    case
                        Engine.foldlS
                            (\( name, fieldExpr ) acc sx ->
                                case translate fieldExpr sx of
                                    ( me, sx1 ) ->
                                        ( ( name, me ) :: acc, sx1 )
                            )
                            []
                            (Dict.toList fields)
                            s1
                    of
                        ( monoFieldsRev, s2 ) ->
                            let
                                ( recType, s3 ) =
                                    Engine.consS (recordTypeFromFields monoFieldsRev) s2
                            in
                            ( Mono.MonoRecordCreate monoFieldsRev recType, s3 )

        TOpt.TrackedRecord _ fields meta ->
            case
                connectRecordFields
                    (List.map (\( locName, e ) -> ( A.toValue locName, e )) (DMap.toList fields))
                    meta.tipe
                    s0
            of
                s1 ->
                    case
                        Engine.foldlS
                            (\( locName, fieldExpr ) acc sx ->
                                case translate fieldExpr sx of
                                    ( me, sx1 ) ->
                                        ( ( A.toValue locName, me ) :: acc, sx1 )
                            )
                            []
                            (DMap.toList fields)
                            s1
                    of
                        ( monoFieldsRev, s2 ) ->
                            let
                                ( recType, s3 ) =
                                    Engine.consS (recordTypeFromFields monoFieldsRev) s2
                            in
                            ( Mono.MonoRecordCreate monoFieldsRev recType, s3 )

        TOpt.Access record _ fieldName meta ->
            case translateAccess record fieldName meta s0 of
                ( access, s1 ) ->
                    ( access, publishType meta.tipe (Mono.typeOf access) s1 )

        TOpt.Update _ record updates meta ->
            -- An update has exactly its record's type; unconnected, a let-polymorphic record's variables stay open.
            translateUpdate record updates meta.tipe (connectTypes (TOpt.typeOf record) meta.tipe s0)

        TOpt.Let grouping def body meta ->
            -- Same type to the type checker, but the two occurrences can have separate set slots;
            -- see the Destruct arm.
            translateLet grouping def body meta.tipe (connectTypes (TOpt.typeOf body) meta.tipe s0)
                |> Tuple.mapSecond (Engine.closeBinding s0)

        TOpt.Case label root decider jumps meta ->
            case classifyAs Mono.tkClassCase meta.tipe s0 of
                ( monoTypeFromCan, s1 ) ->
                    case specializeDecider meta.tipe root decider s1 of
                        ( monoDecider, s2 ) ->
                            case specializeJumps meta.tipe jumps s2 of
                                ( monoJumps, s3 ) ->
                                    ( Mono.MonoCase label
                                        root
                                        monoDecider
                                        monoJumps
                                        (if Mono.containsAnyMVar monoTypeFromCan then
                                            inferCaseType monoJumps monoDecider monoTypeFromCan

                                         else
                                            monoTypeFromCan
                                        )
                                    , caseAnnoCensus monoTypeFromCan monoDecider monoJumps s3
                                    )

        TOpt.Destruct destructor body meta ->
            let
                (TOpt.Destructor dname path dmeta) =
                    destructor
            in
            -- The body is connected to the node's type first, as `specializeChoice` does for an inline leaf.
            -- In a branch such as `Just x -> f x`, which is a Destruct around the value, the call's result
            -- set would otherwise never reach the case's set, and a sibling branch's set would read back
            -- as the case's complete set.
            --
            -- A number slot projected from a let-bound number root is translated body first by
            -- `specializeNumberDestruct`, so its uses decide the root's instances. The slot may be a scalar or a
            -- compound with a `number` variable (a tuple, list, record or custom field); a compound slot is then a
            -- number root itself for the names destructured from it, or read from it, below.
            (case connectTypes (TOpt.typeOf body) meta.tipe s0 of
                s0d ->
                    case Engine.numberMultiRootType (pathRootName path) s0d of
                        ( maybeRootType, s1 ) ->
                            case maybeRootType of
                                Just eagerRootType ->
                                    case classifyAs Mono.tkClassDestr dmeta.tipe s1 of
                                        ( eagerLeaf, s2 ) ->
                                            case
                                                if isScalarNumber eagerLeaf || mentionsNumberVar eagerLeaf then
                                                    refineRootInstance eagerRootType path eagerLeaf s2

                                                else
                                                    ( Nothing, s2 )
                                            of
                                                ( Just _, s3 ) ->
                                                    specializeNumberDestruct dname path dmeta (pathRootName path) eagerRootType body s3

                                                ( Nothing, s3 ) ->
                                                    case refinedSlotRoot eagerRootType path eagerLeaf s3 of
                                                        ( Just refinedRootType, s4 ) ->
                                                            -- A slot whose type is already concrete here, such as a list's tail at `List Float`
                                                            -- in a `Float` copy, is read from the root's instance at that type.
                                                            case Engine.recordNumberInstance (pathRootName path) refinedRootType s4 of
                                                                ( ( freshRootName, _ ), s5 ) ->
                                                                    generalDestruct
                                                                        (TOpt.Destructor dname (replacePathRoot freshRootName path) dmeta)
                                                                        body
                                                                        meta
                                                                        (Engine.insertVar freshRootName refinedRootType s5)

                                                        ( Nothing, s4 ) ->
                                                            generalDestruct destructor body meta s4

                                Nothing ->
                                    generalDestruct destructor body meta s1
            )
                |> Tuple.mapSecond (Engine.closeBinding s0)

        TOpt.Accessor region fieldName meta ->
            case classifyAs Mono.tkClassMisc meta.tipe s0 of
                ( monoType, s1 ) ->
                    if ResolveAccessorValues.accessorTypeNeedsDefer monoType then
                        ( Mono.MonoAccessorValue region fieldName monoType, s1 )

                    else
                        case Engine.enqueueSpec MonoKeys.reservedFor (Mono.Accessor fieldName) monoType s1 of
                            ( specId, s2 ) ->
                                ( Mono.MonoVarGlobal region specId monoType, s2 )

        TOpt.Function srcLam params body meta ->
            specializeLambda srcLam params body meta.tipe s0

        TOpt.TrackedFunction srcLam trackedParams body meta ->
            specializeLambda srcLam (List.map (\( locName, pt ) -> ( A.toValue locName, pt )) trackedParams) body meta.tipe s0

        TOpt.Shader src attributes uniforms meta ->
            -- A GLSL shader becomes a kernel call; `shaderKernelCall` lists its arguments.
            case classifyAs Mono.tkClassMisc meta.tipe s0 of
                ( monoType, s1 ) ->
                    ( shaderKernelCall A.zero src attributes uniforms monoType, s1 )


{-| Builds the call of the kernel `Elm.Kernel.WebGL.shader` that a GLSL shader
of type `shaderType` becomes. Its arguments are the shader's source, unescaped
(`Shader.unescape`), and the names of its attributes and of its uniforms, as two
lists in `EverySet.toList` order.
-}
shaderKernelCall : A.Region -> Shader.Source -> EverySet.EverySet String Name -> EverySet.EverySet String Name -> Mono.MonoType -> Mono.MonoExpr
shaderKernelCall region (Shader.Source src) attributes uniforms shaderType =
    let
        strings =
            Mono.mList Mono.MString

        nameList names =
            Mono.MonoList region
                (List.map (\name -> Mono.MonoLiteral (Mono.LStr name) Mono.MString) (EverySet.toList names))
                strings

        kernel =
            Mono.MonoVarKernel region "Elm" "WebGL" "shader" (Mono.mFunction Mono.topSynth [ Mono.MString, strings, strings ] shaderType)
    in
    Mono.MonoCall region
        kernel
        [ Mono.MonoLiteral (Mono.LStr (Shader.unescape src)) Mono.MString
        , nameList attributes
        , nameList uniforms
        ]
        shaderType
        Mono.defaultCallInfo


{-| Translates one condition and branch value of an `if`, connecting the
branch value's type to the `if`'s type after the condition is translated and
before the value is.
-}
translateIfBranch : Can.Type TypeIds.MVarId -> ( TOpt.Expr TypeIds.MVarId, TOpt.Expr TypeIds.MVarId ) -> Step ( Mono.MonoExpr, Mono.MonoExpr )
translateIfBranch ifCanType ( cond, bodyExpr ) s0 =
    case translate cond s0 of
        ( monoCond, s1 ) ->
            case translate bodyExpr (connectTypes (TOpt.typeOf bodyExpr) ifCanType s1) of
                ( monoBody, s2 ) ->
                    ( ( monoCond, monoBody ), s2 )



-- ====== RECURSIVE CYCLES ======


{-| Specializes the member `name` of a group of mutually recursive definitions
at `demand`, producing that member's node only.

A reference to a member, from inside the group or outside it, demands a spec of
that member alone, so each member gets nodes of its own, made in separate work
items. A `name` that matches no member aborts the build.

-}
specializeCycle : Name -> List ( Name, TOpt.Expr TypeIds.MVarId ) -> List (TOpt.Def TypeIds.MVarId) -> Mono.MonoType -> Step Mono.MonoNode
specializeCycle name valueDefs funcDefs demand =
    case listFind (\d -> cycleDefName d == name) funcDefs of
        Just def ->
            specializeCycleFuncDef def demand

        Nothing ->
            case listFind (\( n, _ ) -> n == name) valueDefs of
                Just ( _, vexpr ) ->
                    specializeCycleValue vexpr demand

                Nothing ->
                    Engine.crashFailure (EngineBug ("cycle member not found: " ++ name))


{-| Returns the name a definition binds.
-}
cycleDefName : TOpt.Def TypeIds.MVarId -> Name
cycleDefName def =
    case def of
        TOpt.Def _ n _ _ ->
            n

        TOpt.TailDef _ n _ _ _ _ ->
            n


{-| Returns the first element that satisfies `pred`.
-}
listFind : (a -> Bool) -> List a -> Maybe a
listFind pred xs =
    List.head (List.filter pred xs)


{-| Specializes a value (non-function) member of a recursive group at `demand`
as a `MonoDefine`.
-}
specializeCycleValue : TOpt.Expr TypeIds.MVarId -> Mono.MonoType -> Step Mono.MonoNode
specializeCycleValue vexpr demand s0 =
    case translate vexpr (demandUnifyRoot (TOpt.typeOf vexpr) demand vexpr s0) of
        ( monoExpr, s1 ) ->
            ( Mono.MonoDefine monoExpr (Mono.typeOf monoExpr), s1 )



-- ====== PORTS ======


{-| Specializes the port `name` of module `home` at `requestedMonoType`, the
one-parameter function type from `paramType` to `resultType`, as a closure that
calls the kernel `Elm.Platform.leaf` with the port's name and its argument: the
payload of an outgoing port, the tagger of an incoming one. The closure calls no
encoder or decoder. The port is recorded with its payload type
(`Mono.portPayloadType`). With LSS on, the lambda sets of the port's type are
made ⊤ in the store first; the node keeps `requestedMonoType` as it is.
-}
specializePort : Bool -> ModuleName.Canonical -> Name -> Can.Type TypeIds.MVarId -> Mono.MonoType -> Mono.MonoType -> Mono.MonoType -> Step Mono.MonoNode
specializePort incoming home name canType requestedMonoType paramType resultType s0 =
    case poisonPortArrowsIfOn canType s0 of
        s1 ->
            specializePortBody incoming home name canType requestedMonoType paramType resultType s1


{-| Makes every lambda set in `canType` ⊤ in the store when LSS is on.
-}
poisonPortArrowsIfOn : Can.Type TypeIds.MVarId -> Engine.S -> Engine.S
poisonPortArrowsIfOn canType s =
    if s.env.lss.enabled then
        case Store.loadTypeS canType s of
            ( v, s1 ) ->
                case Store.poisonArrowSets v s1 of
                    s2 ->
                        Engine.bumpWidenedByKernel s2

    else
        s


{-| Builds the port closure that `specializePort` describes. The leaf kernel's
value parameter is given the type `Mono.portLeafValueType`, whatever the payload
type is.
-}
specializePortBody : Bool -> ModuleName.Canonical -> Name -> Can.Type TypeIds.MVarId -> Mono.MonoType -> Mono.MonoType -> Mono.MonoType -> Step Mono.MonoNode
specializePortBody incoming home name canType requestedMonoType paramType resultType s0 =
    -- Classifying the port's type records its read-backs for the saturation check.
    case classifyAs Mono.tkClassMisc canType (demandUnify canType requestedMonoType s0) of
        ( _, s1 ) ->
            case allocLambdaId s1 of
                ( lambdaId, s3 ) ->
                    let
                        portGlobal =
                            Mono.Global home name

                        portName =
                            Name.toElmString name

                        region =
                            A.zero

                        paramName =
                            "_eco_port_arg"

                        paramVar =
                            Mono.MonoVarLocal paramName paramType

                        nameLit =
                            Mono.MonoLiteral (Mono.LStr portName) Mono.MString

                        leafKernel =
                            Mono.MonoVarKernel region "Elm" "Platform" "leaf" (Mono.mFunction Mono.topSynth [ Mono.MString, Mono.portLeafValueType ] resultType)

                        closureInfo =
                            { lambdaId = lambdaId
                            , srcLambda = Nothing
                            , lssMember = Nothing
                            , captures = []
                            , params = [ ( paramName, paramType ) ]
                            , closureKind = Nothing
                            , captureAbi = Nothing
                            }

                        wrapper =
                            Mono.MonoClosure closureInfo
                                (Mono.MonoCall region leafKernel [ nameLit, paramVar ] resultType Mono.defaultCallInfo)
                                requestedMonoType

                        registration =
                            { name = portName
                            , key = Mono.toComparableGlobal portGlobal
                            , incoming = incoming
                            , payloadType = Mono.portPayloadType incoming paramType
                            }
                    in
                    if incoming then
                        ( Mono.MonoPortIncoming wrapper requestedMonoType, recordPort registration s3 )

                    else
                        ( Mono.MonoPortOutgoing wrapper requestedMonoType, recordPort registration s3 )


{-| Adds a port registration to the state unless one with the same key is
already there.
-}
recordPort : Mono.PortRegistration -> Engine.S -> Engine.S
recordPort reg s0 =
    let
        s : Engine.S
        s =
            Engine.recordWrite (Engine.WrotePort reg) s0
    in
    if List.any (\p -> p.key == reg.key) s.ports then
        s

    else
        { s | ports = reg :: s.ports }


{-| Specializes a function member of a recursive group at `demand`.

A plain definition is translated after `demandUnifyRoot` seeds its annotation. A
tail-recursive definition becomes a `MonoTailFunc`. With LSS on, its type takes
its structure from classifying the annotation and its lambda sets from the
seeded annotation in the store, in which the parameters that a tail call changes
were made ⊤ first (`poisonTailCallChangedParams`). Each parameter is classified,
and given the sets peeled from that type when the type has as many parameters.
With LSS off, the parameters and type are classified only.

-}
specializeCycleFuncDef : TOpt.Def TypeIds.MVarId -> Mono.MonoType -> Step Mono.MonoNode
specializeCycleFuncDef def demand =
    case def of
        TOpt.Def _ _ body defType ->
            \sIn ->
                case translate body (demandUnifyRoot defType demand body sIn) of
                    ( monoExpr, s1 ) ->
                        ( Mono.MonoDefine monoExpr (Mono.typeOf monoExpr), s1 )

        TOpt.TailDef _ tailName typedArgs body defType _ ->
            \sIn ->
                if sIn.env.lss.enabled then
                    -- Classifying puts ⊤ on the type's own arrows, so the demand's lambda sets
                    -- are read from the seeded variable.
                    case demandUnifyVar defType demand sIn of
                        ( annVar, s1a ) ->
                            let
                                s1 =
                                    poisonTailCallChangedParams tailName typedArgs body annVar s1a
                            in
                            case Store.zonkToMono annVar s1 of
                                ( zonkedType, s1b ) ->
                                    case classifyAs Mono.tkClassLet defType s1b of
                                        ( classifiedType, s2 ) ->
                                            let
                                                -- Structure from classify, lambda sets from the zonk (see `Mono.overlayAnnotations`).
                                                funcType =
                                                    Mono.overlayAnnotations classifiedType zonkedType

                                                peeled =
                                                    extractFieldTypes (List.length typedArgs) funcType
                                            in
                                            case
                                                if List.length peeled == List.length typedArgs then
                                                    Engine.traverse
                                                        (\( ( locName, argType ), peeledType ) sx ->
                                                            case classifyAs Mono.tkClassParam argType sx of
                                                                ( mt, sx1 ) ->
                                                                    ( ( A.toValue locName, Mono.overlayAnnotations mt peeledType ), sx1 )
                                                        )
                                                        (List.map2 Tuple.pair typedArgs peeled)
                                                        s2

                                                else
                                                    Engine.traverse
                                                        (\( locName, argType ) sx ->
                                                            case classifyAs Mono.tkClassParam argType sx of
                                                                ( mt, sx1 ) ->
                                                                    ( ( A.toValue locName, mt ), sx1 )
                                                        )
                                                        typedArgs
                                                        s2
                                            of
                                                ( monoParams, s3 ) ->
                                                    case withLoopFrame typedArgs (Engine.scoped (\sx -> translate body (insertVars monoParams sx))) s3 of
                                                        ( monoBody, s4 ) ->
                                                            ( Mono.MonoTailFunc monoParams monoBody funcType, s4 )

                else
                    case
                        Engine.traverse
                            (\( locName, argType ) sx ->
                                case classifyAs Mono.tkClassParam argType sx of
                                    ( mt, sx1 ) ->
                                        ( ( A.toValue locName, mt ), sx1 )
                            )
                            typedArgs
                            (demandUnify defType demand sIn)
                    of
                        ( monoParams, s1 ) ->
                            case classifyAs Mono.tkClassLet defType s1 of
                                ( funcType, s2 ) ->
                                    case withLoopFrame typedArgs (Engine.scoped (\sx -> translate body (insertVars monoParams sx))) s2 of
                                        ( monoBody, s3 ) ->
                                            ( Mono.MonoTailFunc monoParams monoBody funcType, s3 )



-- ====== CONSTRUCTOR / ENUM NODES ======


{-| Specializes the constructor `name` of module `home` at `demand` as a
`MonoCtor`.

The constructor's type is unified with the demand and read back; its first
`arity` parameter types are the field types. The node's result type is what is
left of the demand itself after `arity` arrows. A mismatch with the demand
aborts the build.

-}
specializeCtorViaScheme : ModuleName.Canonical -> Name -> Int -> Int -> Can.Type TypeIds.MVarId -> Mono.MonoType -> Step Mono.MonoNode
specializeCtorViaScheme home name tag arity canType demand s0 =
    case Store.loadTypeS canType s0 of
        ( annVar, s1 ) ->
            case Store.monoTypeToVarS demand s1 of
                ( demandVar, s2 ) ->
                    case Store.unifyStrict annVar demandVar s2 of
                        ( _, s3 ) ->
                            case Store.zonkToMono annVar s3 of
                                ( ctorMonoType, s4 ) ->
                                    ( Mono.MonoCtor home
                                        { name = name, tag = tag, fieldTypes = extractFieldTypes arity ctorMonoType }
                                        (extractCtorResultType arity demand)
                                    , s4
                                    )


{-| Specializes the constructor `name` of module `home`, which has no fields, at
`demand` as a `MonoEnum`, whose type is the constructor's type unified with the
demand and read back.
-}
enumNode : ModuleName.Canonical -> Name -> Int -> Can.Type TypeIds.MVarId -> Mono.MonoType -> Step Mono.MonoNode
enumNode home name tag canType demand s0 =
    case Store.loadTypeS canType s0 of
        ( annVar, s1 ) ->
            case Store.monoTypeToVarS demand s1 of
                ( demandVar, s2 ) ->
                    case Store.unifyStrict annVar demandVar s2 of
                        ( _, s3 ) ->
                            case Store.zonkToMono annVar s3 of
                                ( monoType, s4 ) ->
                                    ( Mono.MonoEnum home name tag monoType, s4 )


{-| Returns the parameter types of a function type, taking whole stages until at
least `n` parameters are collected, so it can return more than `n`. Returns
fewer when the type runs out of arrows.
-}
extractFieldTypes : Int -> Mono.MonoType -> List Mono.MonoType
extractFieldTypes n monoType =
    if n <= 0 then
        []

    else
        case monoType of
            Mono.MFunction _ args result ->
                List.map Hash.value args ++ extractFieldTypes (n - List.length args) (Hash.value result)

            _ ->
                []


{-| Returns what is left of a function type after removing `n` stages, or the
type itself where it runs out of arrows. Each stage counts as one, whatever its
number of parameters.
-}
extractCtorResultType : Int -> Mono.MonoType -> Mono.MonoType
extractCtorResultType n monoType =
    if n <= 0 then
        monoType

    else
        case monoType of
            Mono.MFunction _ _ result ->
                extractCtorResultType (n - 1) (Hash.value result)

            _ ->
                monoType



-- ====== CLOSURES ======


{-| Specializes a lambda as a `MonoClosure`.

Its type comes from `classifyLambdaHead`, which under LSS also gives the
lambda's own member id. The parameter types are peeled from that type, or
classified one by one when the type has too few arrows. The body is translated
with the parameters in scope, and the captures are computed from the body.
`closureKind` and `captureAbi` are left `Nothing`.

-}
specializeLambda : Maybe TypeIds.SrcLambdaId -> List ( Name, Can.Type TypeIds.MVarId ) -> TOpt.Expr TypeIds.MVarId -> Can.Type TypeIds.MVarId -> Step Mono.MonoExpr
specializeLambda srcLam params body canType s0 =
    case classifyLambdaHead (List.length params) srcLam canType (m2ShapeCensus params body s0) of
        ( ( monoType0, maybeMember ), s1 ) ->
            let
                -- The peel stays concrete where only the function type's variables were unified.
                peeled =
                    extractFieldTypes (List.length params) monoType0

                ( monoParams, s2 ) =
                    if List.length peeled == List.length params then
                        ( List.map2 (\( nm, _ ) pt -> ( nm, pt )) params peeled, s1 )

                    else
                        Engine.traverse
                            (\( name, paramCanType ) sx ->
                                case classifyAs Mono.tkClassParam paramCanType sx of
                                    ( mt, sx1 ) ->
                                        ( ( name, mt ), sx1 )
                            )
                            params
                            s1
            in
            case allocLambdaId (connectLambdaResult (List.length params) canType body s2) of
                ( lambdaId, s3 ) ->
                    case Engine.scoped (\sx -> translate body (insertVars monoParams sx)) s3 of
                        ( monoBody, s4 ) ->
                            -- `monoType0` was read before the body was translated.
                            ( Mono.MonoClosure
                                { lambdaId = lambdaId
                                , srcLambda = srcLam

                                -- The same id the lambda's type carries in its sets.
                                , lssMember = maybeMember
                                , captures = Closure.computeClosureCaptures monoParams monoBody
                                , params = monoParams
                                , closureKind = Nothing
                                , captureAbi = Nothing
                                }
                                monoBody
                                monoType0
                            , s4
                            )


{-| Connects, with LSS on, a lambda's body to the result of the lambda's type
`canType`, which is what follows its first `n` arrows, so that the functions the
body returns reach the sets of that type. The two usually have the same arrows,
but not when the body is a name typed by an annotation.
-}
connectLambdaResult : Int -> Can.Type TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId -> Engine.S -> Engine.S
connectLambdaResult n canType body s0 =
    if not (s0.env.lss.enabled && LssInfer.canTypeMentionsArrow (TOpt.typeOf body)) then
        s0

    else
        case Store.loadTypeS canType s0 of
            ( funcVar, s1 ) ->
                unifyResultWithExpected funcVar n (TOpt.typeOf body) s1


{-| Returns a lambda's type and, under LSS, the member id minted for it.

With LSS off this is the classified type and no member.

With LSS on, the lambda's type is loaded into the store, members are written into
the sets of the first `arity` arrows of its result spine, and the type is read
back, so those arrows carry them together with whatever the demand put there. The
member is the lambda's own, except below the head arrow of a lambda recorded as a
root (see below), where it is a partial application of the global. `arity` is the
lambda's parameter count, so the arrows of a function the body returns are not
marked. The structure of the result still comes from classifying `canType`; only
the lambda sets come from the store.

A definition's own lambda uses the annotation variable `demandUnifyRoot` kept,
when its type matches ignoring arrow ids, instead of loading the type through
the item's memos, so the demand's sets reach its parameters. The kept variable
is then cleared. Such a lambda is also recorded as the root lambda of the
current global, so that its member is minted under the global's key, except when
a let-bound function's instance is being translated, where the id would name the
enclosing global instead. The type of any other lambda is widened
(`Engine.widenConsumed`), since what is given the lambda may be translated after
it.

-}
classifyLambdaHead : Int -> Maybe TypeIds.SrcLambdaId -> Can.Type TypeIds.MVarId -> Step ( Mono.MonoType, Maybe Int )
classifyLambdaHead arity srcLam canType s0 =
    if s0.env.lss.enabled then
        let
            ( maybeRootVar, s0b ) =
                case s0.itemAux.lssRootAnn of
                    Just ( annCanType, annVar ) ->
                        -- Arrow ids can differ between occurrences, so the match must ignore them.
                        if sameCanTypeIgnoringArrows annCanType canType then
                            let
                                aux0 =
                                    s0.itemAux
                            in
                            -- `hitExact` also counts the matches that are equal including arrow ids.
                            ( Just annVar
                            , Engine.bumpArgFlowCensus "rootAnn|hit"
                                (if annCanType == canType then
                                    Engine.bumpArgFlowCensus "rootAnn|hitExact" { s0 | itemAux = { aux0 | lssRootAnn = Nothing } }

                                 else
                                    { s0 | itemAux = { aux0 | lssRootAnn = Nothing } }
                                )
                            )

                        else
                            ( Nothing, Engine.bumpArgFlowCensus "rootAnn|missType" s0 )

                    Nothing ->
                        ( Nothing, Engine.bumpArgFlowCensus "rootAnn|absent" s0 )

            -- Record the definition's root lambda so its member is minted under the global's key.
            -- A kernel alias (`LssInfer.kernelAliasOf`) has no root lambda, so it never gets here.
            s0c =
                case ( maybeRootVar, ( srcLam, s0b.currentGlobal ) ) of
                    ( Just _, ( Just lamId, Just (Mono.Global home name) ) ) ->
                        let
                            g =
                                TOpt.Global home name
                        in
                        if s0b.itemAux.retranslating /= Nothing then
                            -- A let-bound function's instance: folding would name the enclosing global
                            -- and give every instance one id. It keeps its own instance-qualified `l|` id.
                            Engine.bumpArgFlowCensus "rootFold|localSkip" s0b

                        else
                            let
                                tbl =
                                    s0b.lssMemberTable
                            in
                            { s0b | lssMemberTable = { tbl | rootLamOf = Kv.insert (Engine.srcLambdaKey lamId) g tbl.rootLamOf } }

                    _ ->
                        s0b
        in
        case
            case maybeRootVar of
                Just annVar ->
                    ( annVar, s0c )

                Nothing ->
                    Store.loadType canType s0c
        of
            ( funcVar, s1 ) ->
                case LssInfer.injectLambdaMemberQualifiedId arity srcLam funcVar s1 of
                    ( maybeMid, s2 ) ->
                        case Store.zonkToMono funcVar s2 of
                            ( zonked, s3 ) ->
                                case classifyAs Mono.tkClassLambda canType s3 of
                                    ( classified, s4 ) ->
                                        let
                                            headType : Mono.MonoType
                                            headType =
                                                Mono.overlayAnnotations classified zonked

                                            ( typeOut, s5 ) =
                                                Engine.consDeepS
                                                    (if maybeRootVar == Nothing then
                                                        -- What is given it may be translated later.
                                                        Engine.widenConsumed True headType

                                                     else
                                                        headType
                                                    )
                                                    s4
                                        in
                                        ( ( typeOut, maybeMid ), s5 )

    else
        case classifyAs Mono.tkClassLambda canType s0 of
            ( classified, s1 ) ->
                ( ( classified, Nothing ), s1 )


{-| Returns a new anonymous lambda id in the current module, from the state's
lambda counter.
-}
allocLambdaId : Step Mono.LambdaId
allocLambdaId =
    \s -> ( Mono.AnonymousLambda s.env.currentModule s.lambdaCounter, { s | lambdaCounter = s.lambdaCounter + 1 } )



-- ====== VAR REFERENCES ======


{-| Translates a reference to a global as a `MonoVarGlobal`. The reference's
type comes from `classifyRef`, with LSS on also widened
(`Engine.widenConsumed`), and a spec of the global at that type is enqueued
(`enqueueSpecStamped`).
-}
translateVarRef : TOpt.Expr TypeIds.MVarId -> A.Region -> TOpt.Global -> Can.Type TypeIds.MVarId -> Step Mono.MonoExpr
translateVarRef refExpr region global canType s0 =
    case classifyRef refExpr canType s0 of
        ( monoType0, s1 ) ->
            let
                ( monoType, s1c ) =
                    if s1.env.lss.enabled then
                        Engine.consDeepS (Engine.widenConsumed True monoType0) s1

                    else
                        ( monoType0, s1 )
            in
            case enqueueSpecStamped global monoType s1c of
                ( specId, s2 ) ->
                    ( Mono.MonoVarGlobal region specId monoType, s2 )


{-| Returns the type of a reference to a global.

With LSS on and an arrow in `canType`, the type is loaded into the store, the
members of the referenced value are written into its sets
(`injectArgLambdaMember`, the same as for a call argument), and the type is read
back. Classifying alone would put ⊤ on the arrows of `canType`, so a bare
reference such as the elements of `[ incr, decr ]` would carry no set. Otherwise
the type is classified.

-}
classifyRef : TOpt.Expr TypeIds.MVarId -> Can.Type TypeIds.MVarId -> Engine.S -> ( Mono.MonoType, Engine.S )
classifyRef refExpr canType s0 =
    if not (s0.env.lss.enabled && LssInfer.canTypeMentionsArrow canType) then
        classifyAs Mono.tkClassMisc canType s0

    else
        case Store.loadTypeS canType s0 of
            ( canVar, s1 ) ->
                Store.zonkToMono canVar (injectArgLambdaMember refExpr canVar s1)


{-| Tells whether a MonoType contains a `CEcoValue` type variable anywhere.
-}
monoTypeMentionsEco : Mono.MonoType -> Bool
monoTypeMentionsEco mt =
    case mt of
        Mono.MVar _ Mono.CEcoValue ->
            True

        Mono.MFunction _ args r ->
            List.any (\child -> monoTypeMentionsEco (Hash.value child)) args || monoTypeMentionsEco (Hash.value r)

        Mono.MList t ->
            monoTypeMentionsEco (Hash.value t)

        Mono.MTuple ts ->
            List.any (\child -> monoTypeMentionsEco (Hash.value child)) (Mono.tupleToList ts)

        Mono.MCustom _ _ args ->
            List.any (\child -> monoTypeMentionsEco (Hash.value child)) args

        Mono.MRecord fields ->
            Dict.foldl (\_ t acc -> acc || monoTypeMentionsEco (Hash.value t)) False fields

        _ ->
            False



-- ====== CALLS ======


{-| Translates a call by the form of its callee: a global or a member of a
recursive group (whose annotation is preferred to the reference's type), a
kernel or `Debug` function, a local (which may be a let-bound function), or any
other expression, which is an indirect call. A reference to a `Box` constructor
is among the others.
-}
translateCall : A.Region -> TOpt.Expr TypeIds.MVarId -> List (TOpt.Expr TypeIds.MVarId) -> Can.Type TypeIds.MVarId -> Step Mono.MonoExpr
translateCall region func args callCanType =
    case func of
        TOpt.VarGlobal funcRegion global funcMeta ->
            \s0 ->
                -- The global's id is looked up once for the whole call.
                case Engine.globalRef global s0 of
                    ( ref, s1 ) ->
                        let
                            funcCanType =
                                case Engine.annotationOfId ref.id s1.env of
                                    Just (Can.Forall _ annType) ->
                                        annType

                                    Nothing ->
                                        funcMeta.tipe
                        in
                        translateGlobalCall region funcRegion ref funcCanType args callCanType s1

        TOpt.VarCycle funcRegion home name funcMeta ->
            -- A recursive group's own member is called as any other global, so that its signature
            -- says which functions the call returns.
            translateCall region (TOpt.VarGlobal funcRegion (TOpt.Global home name) funcMeta) args callCanType

        TOpt.VarKernel funcRegion kernelPrefix home name funcMeta ->
            translateKernelCall region funcRegion kernelPrefix home name ( kernelPrefix, home, name ) funcMeta.tipe args callCanType

        TOpt.VarDebug funcRegion name _ _ funcMeta ->
            translateKernelCall region funcRegion "Elm" "Debug" name ( "Elm", "Debug", name ) funcMeta.tipe args callCanType

        TOpt.TrackedVarLocal _ name funcMeta ->
            -- An untracked `VarLocal` goes to `translateIndirectCall` below.
            localCalleeCall region func name funcMeta args callCanType

        _ ->
            translateIndirectCall region func args callCanType


{-| Translates a call whose callee is a local variable. A let-bound function
goes through `translateLocalMultiCall`, so that its instance is recorded at
the type this call gives it; any other local is called indirectly.
-}
localCalleeCall : A.Region -> TOpt.Expr TypeIds.MVarId -> Name -> TOpt.Meta TypeIds.MVarId -> List (TOpt.Expr TypeIds.MVarId) -> Can.Type TypeIds.MVarId -> Step Mono.MonoExpr
localCalleeCall region func name funcMeta args callCanType s0 =
    case Engine.isLocalMultiTarget name s0 of
        ( isLM, s1 ) ->
            if isLM then
                translateLocalMultiCall region name funcMeta.tipe args callCanType s1

            else
                translateIndirectCall region func args callCanType s1


{-| Translates a call to a let-bound function.

The function's type is instantiated afresh, its parameters are unified with the
arguments' types and its result with the call's type, and the arguments are
translated. The function's instance is then recorded for the read-back type
(`Engine.recordLocalInstance`), and the callee becomes a reference to that
instance's binding (`f`, `f$1`, ...).

-}
translateLocalMultiCall : A.Region -> Name -> Can.Type TypeIds.MVarId -> List (TOpt.Expr TypeIds.MVarId) -> Can.Type TypeIds.MVarId -> Step Mono.MonoExpr
translateLocalMultiCall region name funcCanType args callCanType s0 =
    let
        argCount =
            List.length args
    in
    case instantiateUse (TOpt.VarLocal name { tipe = funcCanType, tvar = Nothing }) s0 of
        ( funcVar, s1 ) ->
            case unifyParamsCollect funcVar args s1 of
                ( argStash, s2 ) ->
                    case unifyResultWithExpected funcVar argCount callCanType s2 of
                        s3 ->
                            case translateArgsWith argStash args s3 of
                                ( monoArgs, s3b ) ->
                                    case censusArgs (TOpt.Global (ModuleName.Canonical ( "local", "local" ) "local") name) args s3b of
                                        s4 ->
                                            case Store.zonkToMono funcVar s4 of
                                                ( funcMonoType, s5 ) ->
                                                    case Engine.recordLocalInstance name funcMonoType s5 |> publishLocalMultiCall name funcVar of
                                                        ( ( freshName, instType, _ ), s6 ) ->
                                                            case localMultiResultType funcVar argCount funcMonoType callCanType s6 of
                                                                ( resultMonoType, s7 ) ->
                                                                    ( Mono.MonoCall region
                                                                        (Mono.MonoVarLocal freshName instType)
                                                                        monoArgs
                                                                        resultMonoType
                                                                        Mono.defaultCallInfo
                                                                    , s7
                                                                    )


{-| Returns the type of a call to a let-bound function (`callResultType`). `funcVar` is the
function's type in the store, and `funcMonoType` that type as it was read before the function's
member was written into it.

A result with functions in it is read again after that write. A partial application shares its
slots with other values of its type, such as the arguments of other calls to the same function, and
until its own member is written it would be given their members alone (LSS\_045).

-}
localMultiResultType : Vars.Variable -> Int -> Mono.MonoType -> Can.Type TypeIds.MVarId -> Step Mono.MonoType
localMultiResultType funcVar argCount funcMonoType callCanType s0 =
    if s0.env.lss.enabled && LssInfer.canTypeMentionsArrow callCanType then
        case Store.zonkToMono funcVar s0 of
            ( published, s1 ) ->
                callResultType argCount published callCanType s1

    else
        callResultType argCount funcMonoType callCanType s0


{-| Translates a call whose callee has no translation of its own in
`translateCall`, such as a local holding a function, a field access or the
result of another call.

The callee's type is first connected to the shape `arg1 -> ... -> result`
(`appShapeConnect`), since the type of a function taken out of a pattern may
meet concrete arguments only here. The arguments and the callee are then
translated, and the call is devirtualized when `devirtDirectTarget` names a
single target and, for a kernel, the kernel's guards accept the call; otherwise
it stays indirect (`indirectCallFallback`). Under `lss.report` the call is
counted as saturating or partial.

-}
translateIndirectCall : A.Region -> TOpt.Expr TypeIds.MVarId -> List (TOpt.Expr TypeIds.MVarId) -> Can.Type TypeIds.MVarId -> Step Mono.MonoExpr
translateIndirectCall region func args callCanType s0 =
    case appShapeConnect func args callCanType s0 of
        s1 ->
            let
                s1b =
                    if not s1.env.lss.report then
                        s1

                    else if List.length args < LssInfer.canTypeArrowDepth (TOpt.typeOf func) then
                        Engine.bumpArgFlowCensus "m2|lamPartialApp" s1

                    else
                        Engine.bumpArgFlowCensus "m2|indirectSat" s1
            in
            translateIndirectCallBody region func args callCanType s1b


{-| Unifies, best effort, the callee's type with `arg1 -> ... -> result`
built from the arguments' and the call's types.

The callee's type is first unified with the type bound to it in the variable
environment (`enrichFromEnv`), which links it to its declaration's types. When
the callee is a local bound by a destructuring pattern, the shape is also
unified with the destructor's type, which carries it back to the value the
function was taken from.

-}
appShapeConnect : TOpt.Expr TypeIds.MVarId -> List (TOpt.Expr TypeIds.MVarId) -> Can.Type TypeIds.MVarId -> Engine.S -> Engine.S
appShapeConnect func args callCanType s0 =
    case Store.loadType (TOpt.typeOf func) s0 of
        ( funcUseVar, s1 ) ->
            case buildAppVar args callCanType (enrichFromEnv func funcUseVar s1) of
                ( appVar, s2 ) ->
                    let
                        s3 =
                            unifyStepBestEffort funcUseVar appVar s2
                    in
                    case accessedLocalName func of
                        Just localName ->
                            case Dict.get localName s3.derivedDestructors of
                                Just dCan ->
                                    case Store.loadTypeS dCan s3 of
                                        ( dVar, s4 ) ->
                                            unifyStepBestEffort dVar appVar s4

                                Nothing ->
                                    s3

                        Nothing ->
                            s3


{-| Returns a store variable for `arg1 -> ... -> result`, one arrow per
argument, loading each argument's type and the call's type.
-}
buildAppVar : List (TOpt.Expr TypeIds.MVarId) -> Can.Type TypeIds.MVarId -> Step Vars.Variable
buildAppVar args callCanType s0 =
    case args of
        [] ->
            Store.loadType callCanType s0

        arg :: rest ->
            case Store.loadType (TOpt.typeOf arg) s0 of
                ( argVar, s1 ) ->
                    case buildAppVar rest callCanType s1 of
                        ( restVar, s2 ) ->
                            Engine.freshVar (Vars.Structure (Vars.Fun1 argVar restVar)) s2


{-| Translates the arguments and the callee of an indirect call, then builds
the call.

When `devirtDirectTarget` names a global, the callee becomes a reference to
that global at the callee's type, so the call is direct. When it names a
kernel, the kernel's ABI type is derived from the call, and the call is direct
only when both kernel guards accept it (`kernelDevirtShapeOk`,
`kernelDevirtEmissionOk`); each refusal is counted. The arguments are
translated once whichever way the call goes.

-}
translateIndirectCallBody : A.Region -> TOpt.Expr TypeIds.MVarId -> List (TOpt.Expr TypeIds.MVarId) -> Can.Type TypeIds.MVarId -> Step Mono.MonoExpr
translateIndirectCallBody region func args callCanType s0 =
    case translateArgsLambdasLast args s0 of
        ( monoArgs, s1 ) ->
            case translate func s1 of
                ( monoFunc, s2 ) ->
                    case devirtDirectTarget func args monoFunc s2 of
                        ( Just (DevirtGlobal ctorGlobal), s3 ) ->
                            case translateVarRef func region ctorGlobal (TOpt.typeOf func) (bumpDevirtDirect s3) of
                                ( ctorRef, s4 ) ->
                                    case classifyAs Mono.tkClassCall callCanType s4 of
                                        ( classifiedResult, s5 ) ->
                                            case indirectResultAnno (Mono.typeOf monoFunc) (List.length args) classifiedResult s5 of
                                                ( resultMonoType, s6 ) ->
                                                    ( Mono.MonoCall region ctorRef monoArgs resultMonoType Mono.defaultCallInfo, s6 )

                        ( Just (DevirtKernel kernelPrefix home name arity guard), s3 ) ->
                            -- Not `translateKernelCall`: that would translate the arguments a second time.
                            case deriveKernelAbiTypeCall ( kernelPrefix, home, name ) (TOpt.typeOf func) args s3 of
                                ( funcMonoType, s4 ) ->
                                    case callResultType (List.length args) funcMonoType callCanType s4 of
                                        ( resultMonoType, s5 ) ->
                                            if not (kernelDevirtShapeOk arity guard funcMonoType) then
                                                indirectCallFallback region monoFunc monoArgs (List.length args) callCanType (bumpKernelDeclineShape () s5)

                                            else if not (kernelDevirtEmissionOk arity guard monoArgs resultMonoType) then
                                                indirectCallFallback region monoFunc monoArgs (List.length args) callCanType (bumpKernelDeclineEmission home name monoArgs resultMonoType s5)

                                            else
                                                -- `kernelDevirtEmissionOk` has checked the argument
                                                -- count against the registered arity.
                                                kernelCallAtDeclaredArity region region kernelPrefix home name (TOpt.typeOf func) funcMonoType monoArgs resultMonoType (Engine.noteRead (Engine.kernelFact ( kernelPrefix, home, name )) (bumpDevirtKernel s5))

                        ( Nothing, s3 ) ->
                            indirectCallFallback region monoFunc monoArgs (List.length args) callCanType s3


{-| The single target an indirect call is rewritten to call directly.

`DevirtGlobal` is a constructor or a global function with a body.
`DevirtKernel` is a kernel function, named by prefix, home and name, that
`KernelFacts` registers for this rewrite, with the registered arity and shape
guard.

-}
type DevirtTarget
    = DevirtGlobal TOpt.Global
    | DevirtKernel Name Name Name Int KernelFacts.ShapeGuard


{-| Returns the number of arguments a call must supply for a kernel to be
called directly in place of an indirect call, with the kernel's shape guard,
or `Nothing` when `KernelFacts` does not register the kernel for that rewrite.
-}
kernelDevirtArity : Name -> Name -> Name -> Maybe ( Int, KernelFacts.ShapeGuard )
kernelDevirtArity prefix home name =
    case KernelFacts.devirtOf ( prefix, home, name ) of
        KernelFacts.DevirtAt arity guard ->
            Just ( arity, guard )

        KernelFacts.DevirtNo ->
            Nothing


{-| Tells whether a kernel's derived ABI type passes the kernel's shape guard
`guard` from `KernelFacts`, for the registered `arity`.

A guard that lists positions requires that none of those positions, peeled from
the derived type, is an unboxed scalar (`unboxedScalar`). For `List.cons` the
positions are the tail and the result, which are lists and so are always boxed;
a derived type with a scalar there means the call's types are not reliable.
Under such a guard, a type with too few parameters fails too. `ShapeAny` accepts
any type.

-}
kernelDevirtShapeOk : Int -> KernelFacts.ShapeGuard -> Mono.MonoType -> Bool
kernelDevirtShapeOk arity guard funcMonoType =
    case guard of
        KernelFacts.ShapeAny ->
            True

        KernelFacts.ShapeNoUnboxedScalarAt positions ->
            case peelArrow arity funcMonoType of
                Just ( argTypes, resultType ) ->
                    List.all (\pos -> not (unboxedScalar (atPosition pos argTypes resultType))) positions

                Nothing ->
                    False


{-| Returns the type at a guard position: a negative position is the result,
otherwise it is the 0-based argument. A position past the last argument also
gives the result.
-}
atPosition : Int -> List Mono.MonoType -> Mono.MonoType -> Mono.MonoType
atPosition pos argTypes resultType =
    if pos < 0 then
        resultType

    else
        case List.drop pos argTypes of
            t :: _ ->
                t

            [] ->
                resultType


{-| Returns the first `n` parameter types of a function type and what
remains, whether the type is curried, flat or a mixture. Returns `Nothing`
when the type has fewer than `n` parameters or when the `n`th falls inside a
stage of several.
-}
peelArrow : Int -> Mono.MonoType -> Maybe ( List Mono.MonoType, Mono.MonoType )
peelArrow n tipe =
    peelArrowGo n tipe []


{-| Does the work of `peelArrow`, with the parameters taken so far in
reverse.
-}
peelArrowGo : Int -> Mono.MonoType -> List Mono.MonoType -> Maybe ( List Mono.MonoType, Mono.MonoType )
peelArrowGo remaining tipe acc =
    if remaining == 0 then
        Just ( List.reverse acc, tipe )

    else
        case tipe of
            Mono.MFunction _ argTypes result ->
                let
                    taken =
                        List.length argTypes
                in
                if taken <= remaining then
                    peelArrowGo (remaining - taken) (Hash.value result) (List.reverse (List.map Hash.value argTypes) ++ acc)

                else
                    Nothing

            _ ->
                Nothing


{-| Tells whether a direct kernel call may be emitted with these translated
arguments and result type.

`kernelDevirtShapeOk` checks the derived type; this checks the types the call
itself has. The call must supply exactly the registered number of arguments, the
guarded positions must not be unboxed scalars, and no argument or result type
may contain a `number` variable anywhere. Such a variable means the types are
not settled yet; it may later be closed to `Int` (see `unboxedScalar`). `arity`
and `guard` are the kernel's registration in `KernelFacts`.

-}
kernelDevirtEmissionOk : Int -> KernelFacts.ShapeGuard -> List Mono.MonoExpr -> Mono.MonoType -> Bool
kernelDevirtEmissionOk arity guard monoArgs resultMonoType =
    let
        argTypes =
            List.map Mono.typeOf monoArgs

        shapeOk =
            case guard of
                KernelFacts.ShapeAny ->
                    True

                KernelFacts.ShapeNoUnboxedScalarAt positions ->
                    List.all (\pos -> not (unboxedScalar (atPosition pos argTypes resultMonoType))) positions
    in
    (List.length monoArgs == arity)
        && shapeOk
        && not (List.any containsCNumber argTypes)
        && not (containsCNumber resultMonoType)


{-| Tells whether a MonoType contains a `number` type variable anywhere.
-}
containsCNumber : Mono.MonoType -> Bool
containsCNumber t =
    case t of
        Mono.MVar _ Mono.CNumber ->
            True

        Mono.MFunction _ argTypes result ->
            List.any (\child -> containsCNumber (Hash.value child)) argTypes || containsCNumber (Hash.value result)

        Mono.MList elem ->
            containsCNumber (Hash.value elem)

        Mono.MTuple elems ->
            List.any (\child -> containsCNumber (Hash.value child)) (Mono.tupleToList elems)

        Mono.MCustom _ _ typeArgs ->
            List.any (\child -> containsCNumber (Hash.value child)) typeArgs

        Mono.MRecord fields ->
            Dict.foldl (\_ ft acc -> acc || containsCNumber (Hash.value ft)) False fields

        _ ->
            False


{-| Tells whether a MonoType is, or will become, an unboxed scalar: `Int`,
`Float`, `Char`, or a `number` variable, which is later closed to `Int`.
-}
unboxedScalar : Mono.MonoType -> Bool
unboxedScalar t =
    case t of
        Mono.MInt ->
            True

        Mono.MFloat ->
            True

        Mono.MChar ->
            True

        Mono.MVar _ Mono.CNumber ->
            True

        _ ->
            False


{-| Builds an indirect call of `monoFunc`, whose result type is classified
from the call's type and given the lambda sets of the callee's own type
(`indirectResultAnno`).
-}
indirectCallFallback : A.Region -> Mono.MonoExpr -> List Mono.MonoExpr -> Int -> Can.Type TypeIds.MVarId -> Step Mono.MonoExpr
indirectCallFallback region monoFunc monoArgs argCount callCanType s0 =
    case classifyAs Mono.tkClassCall callCanType s0 of
        ( classifiedResult, s1 ) ->
            case indirectResultAnno (Mono.typeOf monoFunc) argCount classifiedResult s1 of
                ( resultMonoType, s2 ) ->
                    ( Mono.MonoCall region monoFunc monoArgs resultMonoType Mono.defaultCallInfo, s2 )


{-| Returns the single target an indirect call can be rewritten to call
directly, if there is one.

There is one only when LSS is on, the callee is a local variable (so dropping
the callee expression drops no computation), and the head lambda set of the
callee's translated type has exactly one member. A member that stands for a
global (`Engine.standaloneMemberGlobal`) is decided by `devirtGlobalTarget`,
unless the global is an alias of a kernel, which is never a target. A member
that stands for a kernel is decided by `devirtKernelTarget`. A
partial-application member stands for neither, so it is never a target. A kernel
target also needs the call to supply exactly its registered number of arguments.

-}
devirtDirectTarget : TOpt.Expr TypeIds.MVarId -> List (TOpt.Expr TypeIds.MVarId) -> Mono.MonoExpr -> Step (Maybe DevirtTarget)
devirtDirectTarget func args monoFunc s0 =
    if not s0.env.lss.enabled then
        ( Nothing, s0 )

    else if not (calleeIsPlainVar func) then
        ( Nothing, s0 )

    else
        case Mono.headAnno (Mono.typeOf monoFunc) of
            Mono.LSet [ m ] ->
                case Engine.standaloneMemberGlobal m s0 of
                    ( Nothing, s1 ) ->
                        devirtKernelTarget m (List.length args) s1

                    ( Just ctorGlobal, s1raw ) ->
                        let
                            s1 : Engine.S
                            s1 =
                                Engine.noteRead (Engine.targetFact ctorGlobal) s1raw
                        in
                        case LssInfer.kernelAliasOf ctorGlobal s1 of
                            Just _ ->
                                -- Every member mint maps a kernel alias to its kernel's `k|` member, so this
                                -- is never taken; declining is safe, unlike calling the alias as a global,
                                -- which inlining would turn into an unguarded raw kernel call.
                                ( Nothing, s1 )

                            Nothing ->
                                devirtGlobalTarget ctorGlobal (List.length args) s1

            _ ->
                ( Nothing, s0 )


{-| Returns the global as a direct-call target when it is a constructor or a
global with a body, has an annotation, and its annotation has as many arrows
as the call has arguments (at least one). Otherwise returns `Nothing`.
-}
devirtGlobalTarget : TOpt.Global -> Int -> Step (Maybe DevirtTarget)
devirtGlobalTarget ctorGlobal argCount s1 =
    if not (isCtorNode ctorGlobal s1 || isBodyNode ctorGlobal s1) then
        ( Nothing, s1 )

    else
        case lookupAnnotation ctorGlobal s1 of
            ( Just (Can.Forall _ annType), s2 ) ->
                let
                    arity =
                        arrowSpineLength annType
                in
                if arity >= 1 && arity == argCount then
                    ( Just (DevirtGlobal ctorGlobal), s2 )

                else
                    ( Nothing, s2 )

            ( Nothing, s2 ) ->
                ( Nothing, s2 )


{-| Returns the kernel member `m` stands for as a direct-call target, when
`KernelFacts` registers it and the call supplies exactly its registered number
of arguments. An unregistered kernel and an arity mismatch are each counted.
-}
devirtKernelTarget : Int -> Int -> Step (Maybe DevirtTarget)
devirtKernelTarget m argCount s0 =
    case Engine.standaloneMemberKernel m s0 of
        ( Nothing, s1 ) ->
            ( Nothing, s1 )

        ( Just ( kernelPrefix, home, name ), s1 ) ->
            case kernelDevirtArity kernelPrefix home name of
                Just ( arity, guard ) ->
                    if arity == argCount then
                        ( Just (DevirtKernel kernelPrefix home name arity guard), s1 )

                    else
                        ( Nothing, recordKernelArityMiss s1 )

                Nothing ->
                    ( Nothing, recordKernelMiss home name s1 )


{-| Counts, per kernel and under `lss.report`, a call whose single callee
member is a kernel that `KernelFacts` does not register for direct calls.
-}
recordKernelMiss : Name -> Name -> Engine.S -> Engine.S
recordKernelMiss home name s =
    if not s.env.lss.report then
        s

    else
        let
            stats =
                s.lssStats

            key =
                home ++ "." ++ name
        in
        { s
            | lssStats =
                { stats
                    | kernelMissHist =
                        Dict.update key (\v -> Just (Maybe.withDefault 0 v + 1)) stats.kernelMissHist
                }
        }


{-| Counts, per kernel, a use of a kernel whose `KernelSetFacts` license does
not apply to the type it is used at. Other kernels leave the state unchanged.
-}
recordRefusedLicense : ( String, String, String ) -> Can.Type TypeIds.MVarId -> Engine.S -> Engine.S
recordRefusedLicense ( kPrefix, kHome, kName ) canFuncType s =
    case KernelSetFacts.factFor kPrefix kHome kName of
        Just (KernelSetFacts.TypeFaithful license) ->
            if KernelSetFacts.licenseApplies (Engine.isScalarVar s) license canFuncType then
                s

            else
                let
                    stats =
                        s.lssStats
                in
                { s
                    | lssStats =
                        { stats
                            | kernelUnsolvedHist =
                                Dict.update (kPrefix ++ "." ++ kHome ++ "." ++ kName)
                                    (\v -> Just (Maybe.withDefault 0 v + 1))
                                    stats.kernelUnsolvedHist
                        }
                }

        _ ->
            s


{-| Counts a call that names a registered kernel as its single callee but
supplies a different number of arguments than the kernel is registered for.
-}
recordKernelArityMiss : Engine.S -> Engine.S
recordKernelArityMiss s =
    let
        stats =
            s.lssStats
    in
    { s | lssStats = { stats | declinedKernelArity = stats.declinedKernelArity + 1 } }


{-| Tells whether a global's node, following links, is a `Ctor` or a `Box`. An
`Enum` is not.
-}
isCtorNode : TOpt.Global -> Engine.S -> Bool
isCtorNode g s =
    isCtor (Engine.ifaceOf g s.env) s


{-| Does what `isCtorNode` does for a global of which there is `slot`. A stub has every constructor whole.
-}
isCtor : Maybe Engine.Slot -> Engine.S -> Bool
isCtor slot s =
    case slot of
        Just (Engine.There (TOpt.Ctor _ _ _)) ->
            True

        Just (Engine.There (TOpt.Box _)) ->
            True

        Just (Engine.There (TOpt.Link target)) ->
            isCtor (Engine.slotOf target s.env) s

        _ ->
            False


{-| Tells whether a global's node, following links, has a body: a plain or
tracked definition, or a recursive group.
-}
isBodyNode : TOpt.Global -> Engine.S -> Bool
isBodyNode g s =
    isBody (Engine.ifaceOf g s.env) s


{-| Does what `isBodyNode` does for a global of which there is `slot`.
-}
isBody : Maybe Engine.Slot -> Engine.S -> Bool
isBody slot s =
    case slot of
        Just (Engine.There (TOpt.Define _ _ _)) ->
            True

        Just (Engine.There (TOpt.TrackedDefine _ _ _ _)) ->
            True

        Just (Engine.There (TOpt.Cycle _ _ _ _)) ->
            True

        Just (Engine.There (TOpt.Link target)) ->
            isBody (Engine.slotOf target s.env) s

        Just (Engine.NotDecoded _) ->
            True

        _ ->
            False


{-| Tells whether a callee is a reference to a local variable, as a
`TrackedVarLocal`.
-}
calleeIsPlainVar : TOpt.Expr TypeIds.MVarId -> Bool
calleeIsPlainVar func =
    case func of
        TOpt.TrackedVarLocal _ _ _ ->
            True

        _ ->
            False


{-| Returns the number of arrows along a canonical type's result spine,
without looking through aliases.
-}
arrowSpineLength : Can.Type TypeIds.MVarId -> Int
arrowSpineLength t =
    case t of
        Can.TLambda _ _ rest ->
            1 + arrowSpineLength rest

        _ ->
            0


{-| Counts an indirect call rewritten to call a global directly.
-}
bumpDevirtDirect : Engine.S -> Engine.S
bumpDevirtDirect s =
    let
        stats =
            s.lssStats
    in
    { s | lssStats = { stats | devirtDirect = stats.devirtDirect + 1 } }


{-| Counts an indirect call rewritten to call a kernel directly.
-}
bumpDevirtKernel : Engine.S -> Engine.S
bumpDevirtKernel s =
    let
        stats =
            s.lssStats
    in
    { s | lssStats = { stats | devirtKernel = stats.devirtKernel + 1 } }


{-| Counts a kernel call kept indirect by the shape guard
(`kernelDevirtShapeOk`).
-}
bumpKernelDeclineShape : () -> Engine.S -> Engine.S
bumpKernelDeclineShape () s =
    let
        stats =
            s.lssStats
    in
    { s | lssStats = { stats | declinedKernelShape = stats.declinedKernelShape + 1 } }


{-| Counts a kernel call kept indirect by the emission guard
(`kernelDevirtEmissionOk`), in one of two counters.

For `List.cons` with two arguments whose tail and result are not unboxed
scalars, the decline is counted as caused by a `number` variable. Every other
decline, including every decline for any other kernel, is counted in the
other counter, whatever its cause.

-}
bumpKernelDeclineEmission : Name -> Name -> List Mono.MonoExpr -> Mono.MonoType -> Engine.S -> Engine.S
bumpKernelDeclineEmission home name monoArgs resultMonoType s =
    let
        stats =
            s.lssStats

        isCNumber =
            if home == "List" && name == "cons" then
                case monoArgs of
                    [ _, tailArg ] ->
                        not (unboxedScalar (Mono.typeOf tailArg))
                            && not (unboxedScalar resultMonoType)

                    _ ->
                        False

            else
                False
    in
    if isCNumber then
        { s | lssStats = { stats | declinedKernelCNumber = stats.declinedKernelCNumber + 1 } }

    else
        { s | lssStats = { stats | declinedKernelEmission = stats.declinedKernelEmission + 1 } }


{-| Returns the classified result type of an indirect call, with LSS on given
the lambda sets of what remains of the callee's type after `argCount`
parameters. This is how a member on `f`'s inner arrow reaches the type of
`f 10`. With LSS off the classified type is returned unchanged.
-}
indirectResultAnno : Mono.MonoType -> Int -> Mono.MonoType -> Step Mono.MonoType
indirectResultAnno funcMono argCount classifiedResult s0 =
    if s0.env.lss.enabled then
        ( Mono.overlayAnnotations classifiedResult (peelResultAnno argCount funcMono), s0 )

    else
        ( classifiedResult, s0 )


{-| Returns what remains of a function type after `n` parameters. When `n`
ends inside a stage of several parameters, the rest of that stage keeps the
stage's own lambda set.
-}
peelResultAnno : Int -> Mono.MonoType -> Mono.MonoType
peelResultAnno n t =
    if n <= 0 then
        t

    else
        case t of
            Mono.MFunction anno params ret ->
                let
                    np =
                        List.length params
                in
                if n >= np then
                    peelResultAnno (n - np) (Hash.value ret)

                else
                    Mono.mFunction anno (List.map Hash.value (List.drop n params)) (Hash.value ret)

            _ ->
                t


{-| Translates a call to a global function.

The type the callee is demanded at is found by instantiating its type afresh,
unifying its parameters with the arguments' types and its result with the call's
type, and reading the result back; `translateGlobalCallSlow` does this in full.
There are two faster paths: `translateGlobalCallFast` for a callee whose type
has no variables, and `translateGlobalCallGroundMemo` for a call whose argument
and result types have none. Neither is taken while a let-bound function or
number is having its uses recorded, because the full path records them. With LSS
on, neither is taken unless the callee's signature is trivial, no argument's
type has an arrow, and the call is not a partial application with a
function-typed result (`lssFastOk`, `needsPapSlow`), because the fast paths do
not write the members and signature sets that such a call needs.

-}
translateGlobalCall : A.Region -> A.Region -> Engine.GlobalRef -> Can.Type TypeIds.MVarId -> List (TOpt.Expr TypeIds.MVarId) -> Can.Type TypeIds.MVarId -> Step Mono.MonoExpr
translateGlobalCall region funcRegion ref funcCanType args callCanType s =
    let
        global =
            ref.g
    in
    if List.isEmpty s.numberMulti && List.isEmpty s.localMulti then
        case lssFastOk ref args s of
            ( fastOk, s0 ) ->
                if not fastOk || needsPapSlow ref args callCanType s0 then
                    translateGlobalCallSlow region funcRegion global funcCanType args callCanType s0

                else if groundCanType funcCanType then
                    translateGlobalCallFast region funcRegion ref funcCanType args callCanType s0

                else if groundCanType callCanType && List.all (groundCanType << TOpt.typeOf) args then
                    translateGlobalCallGroundMemo region funcRegion global funcCanType args callCanType s0

                else
                    translateGlobalCallSlow region funcRegion global funcCanType args callCanType s0

    else
        translateGlobalCallSlow region funcRegion global funcCanType args callCanType s


{-| Tells whether a call must take the full path because, with LSS on, it
supplies fewer arguments than the global's declared arity and its result type
has an arrow. Such a partial application gets its member from
`unifyResultThenInjectPap`, which the fast paths do not call. `lssFastOk` never
looks at the call's result type, so `(::) x` would otherwise take a fast path.
-}
needsPapSlow : Engine.GlobalRef -> List (TOpt.Expr TypeIds.MVarId) -> Can.Type TypeIds.MVarId -> Engine.S -> Bool
needsPapSlow ref args callCanType s =
    s.env.lss.enabled
        && canTypeHasArrow callCanType
        && LssInfer.declaredArityOfRef ref s
        > List.length args


{-| Tells whether a call may take a fast path as far as LSS is concerned:
always with LSS off, and with LSS on only when no argument's type has an arrow
and the callee's signature (`LssInfer.signatureFor`, computed on first use) is
trivial.
-}
lssFastOk : Engine.GlobalRef -> List (TOpt.Expr TypeIds.MVarId) -> Step Bool
lssFastOk ref args s =
    if not s.env.lss.enabled then
        ( True, s )

    else if List.any (canTypeHasArrow << TOpt.typeOf) args then
        ( False, s )

    else
        case LssInfer.signatureForRef ref s of
            ( sig, s1 ) ->
                ( sig.trivial, s1 )


{-| Tells whether a canonical type contains an arrow anywhere, including in
an alias's arguments and its expansion.
-}
canTypeHasArrow : Can.Type TypeIds.MVarId -> Bool
canTypeHasArrow t =
    case t of
        Can.TLambda _ _ _ ->
            True

        Can.TVar _ ->
            False

        Can.TType _ _ typeArgs ->
            List.any canTypeHasArrow typeArgs

        Can.TRecord fields _ ->
            Dict.foldl (\_ (Can.FieldType _ ft) acc -> acc || canTypeHasArrow ft) False fields

        Can.TUnit ->
            False

        Can.TTuple a b rest ->
            canTypeHasArrow a || canTypeHasArrow b || Maybe.unwrap False canTypeHasArrow rest

        Can.TAlias _ _ aliasArgs (Can.Filled real) ->
            canTypeHasArrow real || List.any (\( _, at ) -> canTypeHasArrow at) aliasArgs

        Can.TAlias _ _ aliasArgs (Can.Holey real) ->
            canTypeHasArrow real || List.any (\( _, at ) -> canTypeHasArrow at) aliasArgs


{-| Tells whether two canonical types are equal once every arrow id is
ignored. A definition's annotation and its body's type can give the same arrow
different ids, and plain `==` would then not match them. Types that are already
equal are not copied.
-}
sameCanTypeIgnoringArrows : Can.Type TypeIds.MVarId -> Can.Type TypeIds.MVarId -> Bool
sameCanTypeIgnoringArrows a b =
    (a == b) || (stripArrowIds a == stripArrowIds b)


{-| Returns a canonical type with every arrow, at any depth, rebuilt by
`Can.tLambda` without its id, and everything else unchanged.
-}
stripArrowIds : Can.Type TypeIds.MVarId -> Can.Type TypeIds.MVarId
stripArrowIds t =
    case t of
        Can.TLambda _ from to ->
            Can.tLambda (stripArrowIds from) (stripArrowIds to)

        Can.TVar _ ->
            t

        Can.TType home name args ->
            Can.TType home name (List.map stripArrowIds args)

        Can.TRecord fields ext ->
            Can.TRecord (Dict.map (\_ (Can.FieldType i ft) -> Can.FieldType i (stripArrowIds ft)) fields) ext

        Can.TUnit ->
            t

        Can.TTuple x y rest ->
            Can.TTuple (stripArrowIds x) (stripArrowIds y) (Maybe.map stripArrowIds rest)

        Can.TAlias home name args (Can.Filled inner) ->
            Can.TAlias home name (List.map (Tuple.mapSecond stripArrowIds) args) (Can.Filled (stripArrowIds inner))

        Can.TAlias home name args (Can.Holey inner) ->
            Can.TAlias home name (List.map (Tuple.mapSecond stripArrowIds) args) (Can.Holey (stripArrowIds inner))


{-| Tells whether a canonical type has no type variable, counting an
extensible record's extension as one. A holey alias is ground when its
arguments are.
-}
groundCanType : Can.Type TypeIds.MVarId -> Bool
groundCanType canType =
    case canType of
        Can.TVar _ ->
            False

        Can.TLambda _ a b ->
            groundCanType a && groundCanType b

        Can.TType _ _ args ->
            List.all groundCanType args

        Can.TRecord fields maybeExt ->
            case maybeExt of
                Just _ ->
                    False

                Nothing ->
                    List.all (\( _, Can.FieldType _ t ) -> groundCanType t) (Dict.toList fields)

        Can.TUnit ->
            True

        Can.TTuple a b rest ->
            groundCanType a && groundCanType b && Maybe.unwrap True groundCanType rest

        Can.TAlias _ _ _ (Can.Filled inner) ->
            groundCanType inner

        Can.TAlias _ _ aliasArgs (Can.Holey _) ->
            List.all (\( _, t ) -> groundCanType t) aliasArgs


{-| Returns the first parameter type of each of the first `n` stages of a
function type, stopping early where the type runs out of stages. A stage with
several parameters contributes only its first.
-}
mFunctionParams : Int -> Mono.MonoType -> List Mono.MonoType
mFunctionParams n mt =
    if n <= 0 then
        []

    else
        case mt of
            Mono.MFunction _ (p :: _) result ->
                Hash.value p :: mFunctionParams (n - 1) (Hash.value result)

            _ ->
                []


{-| Returns the MonoType of a callee type with no variables, from the
engine's cache at the callee's global id `gid` or else computed without the
store and cached.
-}
cachedSchemeMono : Int -> Can.Type TypeIds.MVarId -> Step Mono.MonoType
cachedSchemeMono gid funcCanType s0 =
    case Engine.lookupSchemeMono gid s0 of
        ( Just mt, s1 ) ->
            ( mt, s1 )

        ( Nothing, s1 ) ->
            computeSchemeMono gid funcCanType s1


{-| Computes the MonoType for `cachedSchemeMono` and caches it at `gid`.
The type is built through the state's intern table, so every call site that
reuses it shares one value.
-}
computeSchemeMono : Int -> Can.Type TypeIds.MVarId -> Step Mono.MonoType
computeSchemeMono gid funcCanType s0 =
    let
        ( mt, intern1 ) =
            Zonk.canTypeToMonoI funcCanType s0.intern
    in
    case Engine.putSchemeMono gid mt { s0 | intern = intern1 } of
        s1 ->
            ( mt, s1 )


{-| Unifies each argument's canonical type that has variables with the
ground parameter type it is paired with (`demandUnify`). Arguments whose types
are already ground are skipped.
-}
flowArgDemands : List ( Mono.MonoType, Can.Type TypeIds.MVarId ) -> Engine.S -> Engine.S
flowArgDemands pairs s0 =
    List.foldl
        (\( paramMono, argCanType ) sAcc ->
            if groundCanType argCanType then
                sAcc

            else
                demandUnify argCanType paramMono sAcc
        )
        s0
        pairs


{-| Translates a call to a global whose type has no variables. The callee's
MonoType is the cached one (`cachedSchemeMono`); the arguments' and the
call's types are unified with its parameters and result where they have
variables, and a spec is enqueued at the callee's type. A call with more
arguments than the type has stages goes to `translateGlobalCallSlow`.
-}
translateGlobalCallFast : A.Region -> A.Region -> Engine.GlobalRef -> Can.Type TypeIds.MVarId -> List (TOpt.Expr TypeIds.MVarId) -> Can.Type TypeIds.MVarId -> Step Mono.MonoExpr
translateGlobalCallFast region funcRegion ref funcCanType args callCanType s0 =
    let
        global =
            ref.g

        argCount =
            List.length args
    in
    case cachedSchemeMono ref.id funcCanType s0 of
        ( funcMonoType, s1 ) ->
            let
                paramMonos =
                    mFunctionParams argCount funcMonoType
            in
            if List.length paramMonos < argCount then
                translateGlobalCallSlow region funcRegion global funcCanType args callCanType s1

            else
                let
                    resultMonoType =
                        peelResult argCount funcMonoType

                    s2 =
                        flowArgDemands (List.map2 Tuple.pair paramMonos (List.map TOpt.typeOf args)) s1

                    s3 =
                        if groundCanType callCanType then
                            s2

                        else
                            demandUnify callCanType resultMonoType s2
                in
                case translateArgsLambdasLast args s3 of
                    ( monoArgs, s4 ) ->
                        case enqueueSpecStamped global funcMonoType s4 of
                            ( specId, s5 ) ->
                                ( Mono.MonoCall region
                                    (Mono.MonoVarGlobal funcRegion specId funcMonoType)
                                    monoArgs
                                    resultMonoType
                                    Mono.defaultCallInfo
                                , s5
                                )


{-| Translates a call to a global whose argument and result types have no
variables, memoizing the outcome.

The memo key is the global together with the function type built from the
argument types and the call's type. On a miss the callee's type is instantiated,
unified with them and read back, the spec is enqueued, and the callee's type,
the result type and the spec id are stored. On a hit those are reused and only
the arguments are translated. The key says nothing about lambda sets, which is
enough because `lssFastOk` keeps calls whose arguments' types have an arrow off
this path.

A call's result type may still have an arrow, and what the store holds for that
arrow comes from the rest of the item that missed. Kept as it is, the entry
would depend on which item asked first, so with LSS on the callee's type is
widened to ⊤ before it is stored.

-}
translateGlobalCallGroundMemo : A.Region -> A.Region -> TOpt.Global -> Can.Type TypeIds.MVarId -> List (TOpt.Expr TypeIds.MVarId) -> Can.Type TypeIds.MVarId -> Step Mono.MonoExpr
translateGlobalCallGroundMemo region funcRegion global funcCanType args callCanType s0 =
    let
        key =
            Mono.SpecKey (toptToMonoGlobal global)
                (Mono.mFunction Mono.topDeclOther
                    (List.map (Zonk.canTypeToMono << TOpt.typeOf) args)
                    (Zonk.canTypeToMono callCanType)
                )
    in
    case Engine.lookupCallMemo key s0 of
        ( Just ( funcMonoType, resultMonoType, specId ), s1 ) ->
            -- The spec was enqueued on the miss, so it is not enqueued again.
            case Engine.traverse translate args s1 of
                ( monoArgs, s2a ) ->
                    let
                        s2 =
                            if s2a.staleLog.on then
                                Engine.recordDemand specId (Tuple.first (stampSelfSpine global funcMonoType s2a)) s2a

                            else
                                s2a
                    in
                    ( Mono.MonoCall region
                        (Mono.MonoVarGlobal funcRegion specId funcMonoType)
                        monoArgs
                        resultMonoType
                        Mono.defaultCallInfo
                    , s2
                    )

        ( Nothing, s1 ) ->
            case instantiate funcCanType s1 of
                ( funcVar, s2 ) ->
                    let
                        s3 =
                            unifyResultWithExpected funcVar
                                (List.length args)
                                callCanType
                                (unifyParamsWithArgExprs funcVar args s2)
                    in
                    case Store.zonkToMono funcVar s3 of
                        ( funcRead, s4 ) ->
                            let
                                -- An arrow of the call's type has a slot in this item's store, so what is
                                -- read back there is this item's; another item must not get it.
                                funcMonoType : Mono.MonoType
                                funcMonoType =
                                    if s4.env.lss.enabled && canTypeHasArrow callCanType then
                                        Mono.widenSets funcRead

                                    else
                                        funcRead
                            in
                            case callResultType (List.length args) funcMonoType callCanType s4 of
                                ( resultMonoType, s5 ) ->
                                    case translateArgsLambdasLast args s5 of
                                        ( monoArgs, s6 ) ->
                                            case enqueueSpecStamped global funcMonoType s6 of
                                                ( specId, s7 ) ->
                                                    ( Mono.MonoCall region
                                                        (Mono.MonoVarGlobal funcRegion specId funcMonoType)
                                                        monoArgs
                                                        resultMonoType
                                                        Mono.defaultCallInfo
                                                    , Engine.putCallMemo key ( funcMonoType, resultMonoType, specId ) s7
                                                    )


{-| Translates a call to a global in full.

The callee's type is instantiated afresh with its signature facts applied
(`instantiateLss`), its parameters are unified with the arguments' types
(`unifyParamsCollect`) and its result with the call's type, and a partial
application gets its member (`unifyResultThenInjectPap`). Only then are the
arguments translated, so that a use of a local inside an argument sees the type
the call demands of it. The callee's type is read back, with LSS on also widened
unless the global is a constructor (`widenLate`), a spec is enqueued at it, and
the call is built.

-}
translateGlobalCallSlow : A.Region -> A.Region -> TOpt.Global -> Can.Type TypeIds.MVarId -> List (TOpt.Expr TypeIds.MVarId) -> Can.Type TypeIds.MVarId -> Step Mono.MonoExpr
translateGlobalCallSlow region funcRegion global funcCanType args callCanType s0 =
    let
        argCount =
            List.length args
    in
    case instantiateLss global funcCanType s0 of
        ( funcVar, s1 ) ->
            case unifyParamsCollect funcVar args s1 of
                ( argStash, s2 ) ->
                    case unifyResultThenInjectPap funcVar argCount callCanType global s2 of
                        s3 ->
                            case translateArgsWith argStash args s3 of
                                ( monoArgs, s3b ) ->
                                    -- After the arguments, so their callees' signatures are already memoized.
                                    case censusArgs global args s3b of
                                        s4 ->
                                            case Store.zonkToMono funcVar s4 of
                                                ( funcRead, s5r ) ->
                                                    let
                                                        ( funcMonoType, s5 ) =
                                                            if s5r.env.lss.enabled && not (isCtorNode global s5r) then
                                                                Engine.consDeepS (widenLate argCount funcRead) s5r

                                                            else
                                                                ( funcRead, s5r )
                                                    in
                                                    case callResultType argCount funcMonoType callCanType s5 of
                                                        ( resultMonoType, s6 ) ->
                                                            case enqueueSpecStamped global funcMonoType s6 of
                                                                ( specId, s7 ) ->
                                                                    ( Mono.MonoCall region
                                                                        (Mono.MonoVarGlobal funcRegion specId funcMonoType)
                                                                        monoArgs
                                                                        resultMonoType
                                                                        Mono.defaultCallInfo
                                                                    , s7
                                                                    )


{-| Returns the type of a global called with `n` arguments with ⊤ in place of
the sets that something translated later could still add to: those of what is
passed to the functions the call returns, and of what the callee passes to the
functions it is given. The sets of the functions the call itself passes stay,
since the arguments have been translated.
-}
widenLate : Int -> Mono.MonoType -> Mono.MonoType
widenLate n monoType =
    case monoType of
        Mono.MFunction anno args ret ->
            if n > 0 then
                Mono.mFunction anno
                    (List.map (\a -> widenGiven (Hash.value a)) args)
                    (widenLate (n - List.length args) (Hash.value ret))

            else
                Engine.widenConsumed True monoType

        _ ->
            Engine.widenConsumed True monoType


{-| Returns the type of an argument with ⊤ on the arrows inside the parameters
of the functions it holds, whose functions the callee supplies.
-}
widenGiven : Mono.MonoType -> Mono.MonoType
widenGiven monoType =
    let
        go : Hash.Hashed Mono.MonoType -> Mono.MonoType
        go t =
            widenGiven (Hash.value t)
    in
    case monoType of
        Mono.MFunction anno args ret ->
            Mono.mFunction anno (List.map (\a -> Mono.widenSets (Hash.value a)) args) (go ret)

        Mono.MList t ->
            Mono.mList (go t)

        Mono.MTuple ts ->
            Mono.mTuple (Mono.tupleMap go ts)

        Mono.MRecord fields ->
            Mono.mRecord (Dict.map (\_ t -> go t) fields)

        Mono.MCustom home name args ->
            Mono.mCustom home name (List.map go args)

        _ ->
            monoType


{-| Counts, under `lss.report`, the arguments of a call to `global` whose
types contain an arrow. Otherwise returns the state unchanged.

An argument that is itself a call is counted under `pop|` by the called
global, by the class of its callee (`argCalleeKey`) and by whether that
callee's memoized signature is trivial, together with how many of the
callee's declared parameters it supplies (`sat|`, `arity|`), the enclosing
global (`encl|`), and a `fan|` key per called global, callee and argument
type. Any other argument is counted under `shape|` by its form
(`argShapeName`). Signatures are read only from the memo, never computed.

-}
censusArgs : TOpt.Global -> List (TOpt.Expr TypeIds.MVarId) -> Engine.S -> Engine.S
censusArgs global args s0 =
    if not s0.env.lss.report then
        s0

    else
        censusArgsGo (TOpt.toComparableGlobal global) args s0


{-| Counts each argument whose type contains an arrow, for `censusArgs`.
-}
censusArgsGo : String -> List (TOpt.Expr TypeIds.MVarId) -> Engine.S -> Engine.S
censusArgsGo hofKey args s0 =
    case args of
        [] ->
            s0

        arg :: rest ->
            if not (canTypeHasArrow (TOpt.typeOf arg)) then
                censusArgsGo hofKey rest s0

            else
                censusArgsGo hofKey rest (censusOneArg hofKey arg s0)


{-| Counts one argument for `censusArgs`.
-}
censusOneArg : String -> TOpt.Expr TypeIds.MVarId -> Engine.S -> Engine.S
censusOneArg hofKey arg s0 =
    case arg of
        TOpt.Call _ func innerArgs _ ->
            let
                calleeKey =
                    argCalleeKey func

                trivialTag =
                    case func of
                        TOpt.VarGlobal _ g _ ->
                            case Engine.memoizedSignatureTrivial g s0 of
                                Just True ->
                                    "1"

                                Just False ->
                                    "0"

                                Nothing ->
                                    "?"

                        _ ->
                            "n/a"

                supplied =
                    List.length innerArgs

                maybeDeclared =
                    case func of
                        TOpt.VarGlobal _ g _ ->
                            Just (LssInfer.declaredArityOf g s0)

                        _ ->
                            Nothing

                satTag =
                    case maybeDeclared of
                        Nothing ->
                            "unknown"

                        Just d ->
                            if d <= 0 then
                                "unknown"

                            else if supplied < d then
                                "partial"

                            else if supplied == d then
                                "saturated"

                            else
                                "over"

                enclKey =
                    case s0.currentGlobal of
                        Just g ->
                            Mono.toComparableGlobal g

                        Nothing ->
                            "(none)"

                base =
                    s0
                        |> Engine.bumpArgFlowCensus "pop|all"
                        |> Engine.bumpArgFlowCensus ("pop|hof=" ++ hofKey)
                        |> Engine.bumpArgFlowCensus ("pop|callee=" ++ calleeKey)
                        |> Engine.bumpArgFlowCensus ("pop|calleeTrivial=" ++ trivialTag)
                        |> Engine.bumpArgFlowCensus ("sat|" ++ satTag)
                        |> Engine.bumpArgFlowCensus ("sat|" ++ calleeKey ++ "|" ++ satTag)
                        |> Engine.bumpArgFlowCensus ("arity|" ++ calleeKey ++ "|d=" ++ Maybe.withDefault "?" (Maybe.map String.fromInt maybeDeclared) ++ "|s=" ++ String.fromInt supplied)
                        |> Engine.bumpArgFlowCensus ("encl|" ++ enclKey)
                        |> Engine.bumpArgFlowCensus ("popt|" ++ hofKey ++ "|triv=" ++ trivialTag)
                        |> Engine.bumpArgFlowCensus ("calleeTriv|" ++ calleeKey ++ "|triv=" ++ trivialTag)
                        |> Engine.bumpArgFlowCensus ("fan|" ++ hofKey ++ "|" ++ calleeKey ++ "|" ++ canKind (TOpt.typeOf arg))
            in
            case ( satTag, maybeDeclared ) of
                ( "partial", Just d ) ->
                    Engine.bumpArgFlowCensus ("sat|partialDepth=" ++ String.fromInt (d - supplied)) base

                _ ->
                    base

        _ ->
            Engine.bumpArgFlowCensus ("shape|" ++ argShapeName arg) s0


{-| Returns the census label for the callee of an argument that is a call:
the global or kernel by name, or one label each for `Debug`, a local and any
other expression.
-}
argCalleeKey : TOpt.Expr TypeIds.MVarId -> String
argCalleeKey func =
    case func of
        TOpt.VarGlobal _ g _ ->
            "g:" ++ TOpt.toComparableGlobal g

        TOpt.VarCycle _ home name _ ->
            "cycle:" ++ TOpt.toComparableGlobal (TOpt.Global home name)

        TOpt.VarKernel _ _ home name _ ->
            "kernel:" ++ home ++ "." ++ name

        TOpt.VarDebug _ _ _ _ _ ->
            "debug"

        TOpt.VarLocal _ _ ->
            "local"

        TOpt.TrackedVarLocal _ _ _ ->
            "local"

        _ ->
            "indirect"


{-| Returns the census label for the form of an argument that is not a call:
a lambda, a global reference (`standalone`), a kernel, an accessor, a local,
a `let` (`letWrapped`), an `if` or `case` (`branchWrapped`), or anything else
(`blind`).
-}
argShapeName : TOpt.Expr TypeIds.MVarId -> String
argShapeName arg =
    case arg of
        TOpt.Function _ _ _ _ ->
            "lambda"

        TOpt.TrackedFunction _ _ _ _ ->
            "lambda"

        TOpt.VarGlobal _ _ _ ->
            "standalone"

        TOpt.VarEnum _ _ _ _ ->
            "standalone"

        TOpt.VarBox _ _ _ ->
            "standalone"

        TOpt.VarCycle _ _ _ _ ->
            "standalone"

        TOpt.VarKernel _ _ _ _ _ ->
            "kernel"

        TOpt.Accessor _ _ _ ->
            "accessor"

        TOpt.VarLocal _ _ ->
            "local"

        TOpt.TrackedVarLocal _ _ _ ->
            "local"

        TOpt.Let _ _ _ _ ->
            "letWrapped"

        TOpt.If _ _ _ ->
            "branchWrapped"

        TOpt.Case _ _ _ _ _ ->
            "branchWrapped"

        _ ->
            "blind"


{-| Translates a call to a kernel function.

The kernel's type is derived from the call first
(`deriveKernelAbiTypeCallStash`), which unifies its parameters with the
arguments' types, so that the arguments are translated with what that settles.

-}
translateKernelCall : A.Region -> A.Region -> Name -> Name -> Name -> ( String, String, String ) -> Can.Type TypeIds.MVarId -> List (TOpt.Expr TypeIds.MVarId) -> Can.Type TypeIds.MVarId -> Step Mono.MonoExpr
translateKernelCall region funcRegion kernelPrefix home name kernelId funcCanType args callCanType s0 =
    case deriveKernelAbiTypeCallStash kernelId funcCanType args (Just callCanType) s0 of
        ( ( funcMonoType, stash ), s1 ) ->
            case translateArgsWith stash args s1 of
                ( monoArgs, s2 ) ->
                    case callResultType (List.length args) funcMonoType callCanType s2 of
                        ( resultMonoType, s3 ) ->
                            kernelCallAtDeclaredArity region funcRegion kernelPrefix home name funcCanType funcMonoType monoArgs resultMonoType (publishType callCanType resultMonoType s3)


{-| Builds the call of a kernel to `monoArgs`, given the kernel's type at the
call (`funcMonoType`, derived from the reference's type `funcCanType`) and the
call's result type.

A kernel takes its declared arity `k` of arguments (`LssInfer.kernelDeclaredArity`).
When the use makes the kernel's result variable a function, its type has more
parameters than that (`Debug.log : String -> a -> a` at `a = String -> String`
has three): the type is cut after the `k`th (`cutKernelType`). A call with more
than `k` arguments becomes the kernel's call of the first `k`, whose result is
applied to the rest by an outer call. Elm evaluates every argument before the
call, so when an argument past `k` may log or crash, every argument that may is
bound to a local first, in order (`bindKernelArgs`); otherwise the kernel would
run before them. A kernel whose declared arity is not known is called as it is.

-}
kernelCallAtDeclaredArity : A.Region -> A.Region -> Name -> Name -> Name -> Can.Type TypeIds.MVarId -> Mono.MonoType -> List Mono.MonoExpr -> Mono.MonoType -> Step Mono.MonoExpr
kernelCallAtDeclaredArity region funcRegion kernelPrefix home name funcCanType funcMonoType monoArgs resultMonoType s0 =
    case LssInfer.kernelDeclaredArity ( kernelPrefix, home, name ) s0 of
        Just k ->
            case cutKernelType k funcMonoType s0 of
                ( kernelType, s1 ) ->
                    if List.length monoArgs <= k then
                        ( Mono.MonoCall region (Mono.MonoVarKernel funcRegion kernelPrefix home name kernelType) monoArgs resultMonoType Mono.defaultCallInfo, s1 )

                    else
                        case callResultType k funcMonoType (dropCanArrows k funcCanType) s1 of
                            ( innerResultType, s2 ) ->
                                case bindKernelArgs k monoArgs s2 of
                                    ( ( bindings, boundArgs ), s3 ) ->
                                        let
                                            inner =
                                                Mono.MonoCall region
                                                    (Mono.MonoVarKernel funcRegion kernelPrefix home name kernelType)
                                                    (List.take k boundArgs)
                                                    innerResultType
                                                    Mono.defaultCallInfo

                                            outer =
                                                Mono.MonoCall region inner (List.drop k boundArgs) resultMonoType Mono.defaultCallInfo
                                        in
                                        ( List.foldr (\( n, e ) body -> Mono.MonoLet (Mono.MonoDef n e) body resultMonoType) outer bindings
                                        , s3
                                        )

        Nothing ->
            ( Mono.MonoCall region (Mono.MonoVarKernel funcRegion kernelPrefix home name funcMonoType) monoArgs resultMonoType Mono.defaultCallInfo, s0 )


{-| Returns a kernel's type cut to its declared arity `k`: when the type has
more than `k` parameters over all its stages, what follows the `k`th is replaced
by a fresh `CEcoValue` variable. That part is a function the kernel returns, and
a function crosses the ABI boxed either way. A type with `k` parameters or
fewer, or `k` below 1, is returned as it is.
-}
cutKernelType : Int -> Mono.MonoType -> Step Mono.MonoType
cutKernelType k monoType s =
    if k < 1 || List.length (Tuple.first (Mono.decomposeFunctionType monoType)) <= k then
        ( monoType, s )

    else
        ( cutAfter k (Mono.MVar s.nextMVarId Mono.CEcoValue) monoType
        , { s | nextMVarId = Id.succ s.nextMVarId }
        )


{-| Returns `monoType` with everything after its `k`th parameter, counted over
its stages, replaced by `tail`.
-}
cutAfter : Int -> Mono.MonoType -> Mono.MonoType -> Mono.MonoType
cutAfter k tail monoType =
    if k <= 0 then
        tail

    else
        case monoType of
            Mono.MFunction anno args result ->
                let
                    params =
                        List.map Hash.value args
                in
                if k >= List.length params then
                    Mono.mFunction anno params (cutAfter (k - List.length params) tail (Hash.value result))

                else
                    Mono.mFunction anno (List.take k params) tail

            _ ->
                monoType


{-| Returns a canonical function type with its first `k` arrows removed,
aliases followed.
-}
dropCanArrows : Int -> Can.Type TypeIds.MVarId -> Can.Type TypeIds.MVarId
dropCanArrows k tipe =
    if k <= 0 then
        tipe

    else
        case tipe of
            Can.TLambda _ _ to ->
                dropCanArrows (k - 1) to

            Can.TAlias _ _ _ (Can.Filled real) ->
                dropCanArrows k real

            Can.TAlias _ _ _ (Can.Holey real) ->
                dropCanArrows k real

            _ ->
                tipe


{-| Returns the arguments of a kernel call split after its `k`th, each that
may log or crash (`mayHaveEffect`) replaced by a local bound to it, with the
bindings in argument order, when one past the `k`th may; otherwise no bindings
and the arguments as they are.
-}
bindKernelArgs : Int -> List Mono.MonoExpr -> Step ( List ( Name, Mono.MonoExpr ), List Mono.MonoExpr )
bindKernelArgs k monoArgs s0 =
    if List.any mayHaveEffect (List.drop k monoArgs) then
        let
            ( revBindings, revArgs, s1 ) =
                List.foldl
                    (\arg ( bs, as_, s ) ->
                        if mayHaveEffect arg then
                            let
                                local =
                                    "$ka" ++ String.fromInt s.kernelArgCounter
                            in
                            ( ( local, arg ) :: bs
                            , Mono.MonoVarLocal local (Mono.typeOf arg) :: as_
                            , { s | kernelArgCounter = s.kernelArgCounter + 1 }
                            )

                        else
                            ( bs, arg :: as_, s )
                    )
                    ( [], [], s0 )
                    monoArgs
        in
        ( ( List.reverse revBindings, List.reverse revArgs ), s1 )

    else
        ( ( [], monoArgs ), s0 )


{-| Tells whether an expression is taken as one whose evaluation could log or
crash: any form but a literal, a reference, an accessor, a closure or the unit
value.
-}
mayHaveEffect : Mono.MonoExpr -> Bool
mayHaveEffect expr =
    case expr of
        Mono.MonoLiteral _ _ ->
            False

        Mono.MonoVarLocal _ _ ->
            False

        Mono.MonoVarGlobal _ _ _ ->
            False

        Mono.MonoVarKernel _ _ _ _ _ ->
            False

        Mono.MonoClosure _ _ _ ->
            False

        Mono.MonoAccessorValue _ _ _ ->
            False

        Mono.MonoUnit ->
            False

        _ ->
            True


{-| Returns a call's result type: what remains of the callee's type after
`argCount` stages, or, when that still has a type variable, the call's own
type classified.
-}
callResultType : Int -> Mono.MonoType -> Can.Type TypeIds.MVarId -> Step Mono.MonoType
callResultType argCount funcMonoType callCanType s0 =
    let
        abiResultType =
            peelResult argCount funcMonoType
    in
    if Mono.containsAnyMVar abiResultType then
        classifyAs Mono.tkClassCall callCanType s0

    else
        ( abiResultType, s0 )


{-| Returns what remains of a function type after `n` stages, each counting
as one whatever its number of parameters, or the type itself where it runs out
of arrows.
-}
peelResult : Int -> Mono.MonoType -> Mono.MonoType
peelResult n monoType =
    if n <= 0 then
        monoType

    else
        case monoType of
            Mono.MFunction _ _ result ->
                peelResult (n - 1) (Hash.value result)

            _ ->
                monoType



-- ====== KERNEL ABI ======


{-| Returns a kernel's type at a call: its type is instantiated afresh, its
parameters are unified with the arguments (`unifyParamsCollect`), and the
result is read back under the kernel's ABI mode (`deriveKernelAbiTypeWith`).
-}
deriveKernelAbiTypeCall : ( String, String, String ) -> Can.Type TypeIds.MVarId -> List (TOpt.Expr TypeIds.MVarId) -> Step Mono.MonoType
deriveKernelAbiTypeCall kernelId canFuncType args s0 =
    case deriveKernelAbiTypeCallStash kernelId canFuncType args Nothing s0 of
        ( ( monoType, _ ), s1 ) ->
            ( monoType, s1 )


{-| Does `deriveKernelAbiTypeCall`, also returning the `ArgStash` of each
argument, for translating the arguments with `translateArgsWith`.

When an argument is a let-bound number (`StashNumberMulti`) and the call's type
is given, the kernel's result is unified with it before the arguments are read
back, as `translateGlobalCallSlow` does for a global. The argument's fresh copy
of its type meets the kernel's parameter, and for a kernel such as
`Basics.mul : number -> number -> number` it can be the result that says whether
this use is an `Int` or a `Float`. When no argument is one, only the lambda sets
of the result and the call's type are joined (`joinKernelResult`).

-}
deriveKernelAbiTypeCallStash : ( String, String, String ) -> Can.Type TypeIds.MVarId -> List (TOpt.Expr TypeIds.MVarId) -> Maybe (Can.Type TypeIds.MVarId) -> Step ( Mono.MonoType, List ArgStash )
deriveKernelAbiTypeCallStash kernelId canFuncType args maybeCallCanType =
    deriveKernelAbiTypeKeeping kernelId canFuncType <|
        \s0 ->
            case instantiate canFuncType s0 of
                ( funcVar, s1 ) ->
                    case unifyParamsCollect funcVar args s1 of
                        ( stash, s2 ) ->
                            case maybeCallCanType of
                                Just callCanType ->
                                    if List.any isStashNumberMulti stash then
                                        ( ( funcVar, stash ), unifyResultWithExpected funcVar (List.length args) callCanType s2 )

                                    else
                                        ( ( funcVar, stash ), joinKernelResult funcVar (List.length args) callCanType s2 )

                                Nothing ->
                                    ( ( funcVar, stash ), s2 )


{-| Joins, with LSS on, the lambda sets of what remains of a kernel's type after
`argCount` arrows with those of the call's type, so that functions the kernel
takes from its arguments and returns, as `List.cons` does, reach the call's
type. The types are not unified. Where the two types stop matching, as when the
kernel's result variable is in no argument, sets of the call's type become ⊤
(`LssInfer.joinArrowSets`).
-}
joinKernelResult : Vars.Variable -> Int -> Can.Type TypeIds.MVarId -> Engine.S -> Engine.S
joinKernelResult funcVar argCount callCanType s0 =
    if not (s0.env.lss.enabled && LssInfer.canTypeMentionsArrow callCanType) then
        s0

    else
        case resultVarAfter funcVar argCount s0 of
            ( maybeResultVar, s1 ) ->
                case Store.loadTypeS callCanType s1 of
                    ( callVar, s2 ) ->
                        case maybeResultVar of
                            Just resultVar ->
                                LssInfer.joinArrowSets identity resultVar callVar s2

                            Nothing ->
                                Store.poisonArrowSets callVar s2


{-| Tells whether an argument's stash is for a let-bound number.
-}
isStashNumberMulti : ArgStash -> Bool
isStashNumberMulti stash =
    case stash of
        StashNumberMulti _ ->
            True

        _ ->
            False


{-| Unifies each parameter of a function variable with the corresponding
argument, as `unifyParamsCollect` does, discarding what it records.
-}
unifyParamsWithArgExprs : Vars.Variable -> List (TOpt.Expr TypeIds.MVarId) -> Engine.S -> Engine.S
unifyParamsWithArgExprs funcVar args s0 =
    Tuple.second (unifyParamsCollect funcVar args s0)


{-| What unifying a callee's parameter with one argument left for that
argument's translation.

`StashLocalMulti` is for an argument that is a reference to a let-bound
function. Its type is instantiated afresh for this call rather than loaded
through the item memo, because a type with variable ids shared with the
function's own type would otherwise change that type. The variable is the
fresh instantiation; the argument's translation reads it back to record the
function's instance at the type this call demands.

`StashNumberMulti` is for an argument that is a reference to a let-bound
number (`translateNumberMultiLet`). A use of such a value carries the binding's
own type, so the uses share its variables; unified directly, an `Int` use and a
`Float` use would meet in one variable. Its type is instantiated afresh for this
call instead, and the argument's translation reads the fresh variable back to
record the number's instance at the type this call demands.

`StashNone` is for every other argument, and for one the function's type has no
parameter for. It is translated normally.

-}
type ArgStash
    = StashNone
    | StashLocalMulti Vars.Variable
    | StashNumberMulti Vars.Variable


{-| Unifies, best effort, each parameter of a function variable with the
corresponding argument, and returns one `ArgStash` per argument.

An argument that refers to a let-bound function or a let-bound number is unified
as a fresh instantiation of its type. Any other argument is unified as
`argUnifyVar` loads it, which also brings in the type bound to a local in the
variable environment and writes the argument's own member into its lambda sets.
When the function variable runs out of arrows, the remaining arguments are left
ununified.

-}
unifyParamsCollect : Vars.Variable -> List (TOpt.Expr TypeIds.MVarId) -> Step (List ArgStash)
unifyParamsCollect funcVar args s0 =
    case args of
        [] ->
            ( [], s0 )

        arg :: rest ->
            case Engine.liftIO (UF.get funcVar) s0 of
                ( desc, s1 ) ->
                    case Store.arrowParts desc.content of
                        Just ( pParam, pRest ) ->
                            case localMultiArgName arg (noteAppliedS desc.content s1) of
                                ( maybeLM, s2 ) ->
                                    case maybeLM of
                                        Just _ ->
                                            -- No `injectArgLambdaMember` here: `translateArgsWith` writes the instance's member.
                                            case instantiateUse arg s2 of
                                                ( freshVar0, s3 ) ->
                                                    case unifyStepBestEffort pParam freshVar0 s3 of
                                                        s4 ->
                                                            case unifyParamsCollect pRest rest s4 of
                                                                ( restStash, s5 ) ->
                                                                    ( StashLocalMulti freshVar0 :: restStash, s5 )

                                        Nothing ->
                                            case numberMultiArgName arg s2 of
                                                ( Just _, s2n ) ->
                                                    -- A let-bound number: each use gets its own copy of the type, so an `Int` use and a `Float` use do not meet.
                                                    case instantiateUse arg s2n of
                                                        ( freshVar0, s3 ) ->
                                                            case unifyStepBestEffort pParam freshVar0 s3 of
                                                                s4 ->
                                                                    case unifyParamsCollect pRest rest s4 of
                                                                        ( restStash, s5 ) ->
                                                                            ( StashNumberMulti freshVar0 :: restStash, s5 )

                                                ( Nothing, s2n ) ->
                                                    case argUnifyVar arg s2n of
                                                        ( argVar, s3 ) ->
                                                            case unifyStepBestEffort pParam argVar s3 of
                                                                s4 ->
                                                                    case unifyParamsCollect pRest rest s4 of
                                                                        ( restStash, s5 ) ->
                                                                            ( StashNone :: restStash, s5 )

                        Nothing ->
                            ( List.map (\_ -> StashNone) args, censusStashMiss args s1 )


{-| Counts, under `lss.report`, the arguments left ununified because the
callee's type ran out of arrows, when at least one of them is a call with an
arrow in its type: how many were left, and each such call by the class of its
callee.
-}
censusStashMiss : List (TOpt.Expr TypeIds.MVarId) -> Engine.S -> Engine.S
censusStashMiss args s0 =
    if not s0.env.lss.report then
        s0

    else
        let
            qualifying =
                List.filter (\a -> isDirectCallShape a && canTypeHasArrow (TOpt.typeOf a)) args
        in
        if List.isEmpty qualifying then
            s0

        else
            List.foldl
                (\a acc ->
                    acc
                        |> Engine.bumpArgFlowCensus "stashmiss|all"
                        |> Engine.bumpArgFlowCensus
                            ("stashmiss|callee="
                                ++ (case a of
                                        TOpt.Call _ f _ _ ->
                                            argCalleeKey f

                                        _ ->
                                            "?"
                                   )
                            )
                )
                (Engine.bumpArgFlowCensus ("stashmiss|remaining=" ++ String.fromInt (List.length args)) s0)
                qualifying


{-| Tells whether an expression is a call.
-}
isDirectCallShape : TOpt.Expr TypeIds.MVarId -> Bool
isDirectCallShape arg =
    case arg of
        TOpt.Call _ _ _ _ ->
            True

        _ ->
            False


{-| Translates a call's arguments, given what `unifyParamsCollect` stashed
for each.

An argument that refers to a let-bound function becomes a reference to the
function's instance at the read-back fresh instantiation. Under LSS that
instance's member is then written into the instantiation
(`injectLocalMultiUseMember`); it is written after the instance is recorded so
that the type the instance is keyed by does not hold it. An argument that refers
to a let-bound number becomes a reference to the number's instance in the same
way, with no member to write. Every other argument is translated normally. The
stash has one entry per argument.

-}
translateArgsWith : List ArgStash -> List (TOpt.Expr TypeIds.MVarId) -> Step (List Mono.MonoExpr)
translateArgsWith stash args s0 =
    traverseByTier (\( _, arg ) -> argTier arg)
        (\( entry, arg ) ->
            case ( entry, accessedLocalName arg ) of
                ( StashLocalMulti v, Just localName ) ->
                    \sa ->
                        case Store.zonkToMono v sa of
                            ( instType0, s1 ) ->
                                case Engine.recordLocalInstance localName instType0 s1 of
                                    ( ( freshName, instType, ord ), s2 ) ->
                                        -- A global or let-bound callee is read back after
                                        -- the arguments, so its type carries this member.
                                        case sealLocalMultiUse localName ord v s2 of
                                            s3 ->
                                                ( Mono.MonoVarLocal freshName instType, s3 )

                ( StashNumberMulti v, Just localName ) ->
                    \sa ->
                        case Store.zonkToMono v sa of
                            ( instType0, s1 ) ->
                                case Engine.recordNumberInstance localName instType0 s1 of
                                    ( ( freshName, instType ), s2 ) ->
                                        ( Mono.MonoVarLocal freshName instType, s2 )

                _ ->
                    translate arg
        )
        (List.map2 Tuple.pair stash args)
        s0


{-| Translates a call's arguments in the order `argTier` gives, lambda
literals last, and returns them in their original order (`traverseByTier`).
-}
translateArgsLambdasLast : List (TOpt.Expr TypeIds.MVarId) -> Step (List Mono.MonoExpr)
translateArgsLambdasLast args =
    traverseByTier argTier translate args


{-| Runs `step` over `items` and returns the results in the order of `items`,
but, with LSS on, runs it over the items in rising order of `tier`, keeping
the order of `items` within one tier.

Call arguments are tiered by `argTier`: lambda literals go last, and references
to global functions just before them.

Translating a lambda literal reads its type back and files the demands of the
calls in its body, so the lambda sets on its parameters must already hold every
function value that can reach them. A sibling argument can add to those sets: in
`List.foldl (\x acc -> andThen (\_ -> f x) acc) (pure ()) xs` the accumulator's
set gets `pure ()`'s member only when the call `pure ()` is translated.
Translated first, the lambda would see a set without it, file `andThen` at a
one-member set, and the call `acc s` inside `andThen` would become a direct call
to the lambda, which is wrong for the first iteration.

A reference to a global function has the same need: translating it files the
global's specialization at the sets its type has at that moment. In
`List.map2 (<|) [ isA, isB ] xs` the sets of `(<|)`'s first parameter get
`isB`'s member only when the list is translated; translated first, `(<|)` would
be filed at a set that a sibling can still grow. Such a reference goes after the
other arguments but before the lambda literals, because its own translation
writes its signature's sets (`LssInfer.connectRefSignature`), which a lambda
sibling may need.

-}
traverseByTier : (a -> Int) -> (a -> Step b) -> List a -> Step (List b)
traverseByTier tier step items s0 =
    if not s0.env.lss.enabled then
        Engine.traverse step items s0

    else
        let
            tiered =
                List.indexedMap (\i item -> ( tier item, i, item )) items
        in
        if List.all (\( t, _, _ ) -> t == 0) tiered then
            Engine.traverse step items s0

        else
            let
                indexedStep ( _, i, item ) sx =
                    case step item sx of
                        ( result, sy ) ->
                            ( ( i, result ), sy )
            in
            case Engine.traverse indexedStep (List.sortBy (\( t, i, _ ) -> ( t, i )) tiered) s0 of
                ( results, s1 ) ->
                    ( List.map Tuple.second (List.sortBy Tuple.first results), s1 )


{-| Returns the tier `traverseByTier` translates a call's argument in: 2, the
last, for a lambda literal, 1 for a reference to a global or a member of a
recursive group whose type is a function, and 0 for any other argument.
-}
argTier : TOpt.Expr TypeIds.MVarId -> Int
argTier arg =
    if isLambdaLiteral arg then
        2

    else
        case arg of
            TOpt.VarGlobal _ _ _ ->
                if headIsArrow (TOpt.typeOf arg) then
                    1

                else
                    0

            TOpt.VarCycle _ _ _ _ ->
                if headIsArrow (TOpt.typeOf arg) then
                    1

                else
                    0

            _ ->
                0


{-| Returns the source lambda id and parameter count of a let-bound function's
right-hand side when it is a `TrackedFunction` with an id.
-}
rhsLamOf : TOpt.Expr TypeIds.MVarId -> Maybe ( TypeIds.SrcLambdaId, Int )
rhsLamOf defBody =
    case defBody of
        TOpt.TrackedFunction (Just lam) params _ _ ->
            Just ( lam, List.length params )

        _ ->
            Nothing


{-| Returns the global and the number of arguments supplied when a let-bound
right-hand side is a call of a global with at least one argument and fewer
than the global's declared arity: a partial application.
-}
rhsPapOf : TOpt.Expr TypeIds.MVarId -> Engine.S -> Maybe ( TOpt.Global, Int )
rhsPapOf defBody s =
    case defBody of
        TOpt.Call _ (TOpt.VarGlobal _ g _) args _ ->
            if not (List.isEmpty args) && List.length args < LssInfer.declaredArityOf g s then
                Just ( g, List.length args )

            else
                Nothing

        _ ->
            Nothing


{-| Writes, with LSS on, the member of instance `ord` of the let-bound
function `localName` into the first `arity` arrows of `v`'s result spine,
where `arity` is the right-hand side lambda's parameter count.

The member is minted under the instance's own tag, the same tag its
right-hand side is translated under, so the id written here is the one that
translation mints for the lambda. That tag comes from the place of the `let`
(`NumberMultiEntry.homeTag`), not from the place of the use, which can be inside an
instance of another local function. A right-hand side that is not a lambda goes
to `injectLocalMultiUsePap`.

-}
injectLocalMultiUseMember : Name -> Int -> Vars.Variable -> Engine.S -> Engine.S
injectLocalMultiUseMember localName ord v s0 =
    if not s0.env.lss.enabled then
        s0

    else
        case List.head (List.filter (\e -> e.defName == localName) s0.localMulti) |> Maybe.andThen (\e -> Maybe.map (Tuple.pair e.homeTag) e.rhsLam) of
            Nothing ->
                injectLocalMultiUsePap localName v s0

            Just ( homeTag, ( lam, arity ) ) ->
                let
                    aux0 =
                        s0.itemAux

                    outerTag =
                        aux0.currentLocalInstance
                in
                case Engine.localInstanceTagFor ord { s0 | itemAux = { aux0 | currentLocalInstance = homeTag } } of
                    ( instTag, s1 ) ->
                        let
                            aux1 =
                                s1.itemAux
                        in
                        case LssInfer.injectLambdaMemberQualified arity (Just lam) v { s1 | itemAux = { aux1 | currentLocalInstance = instTag } } of
                            s2 ->
                                let
                                    aux2 =
                                        s2.itemAux
                                in
                                Engine.bumpArgFlowCensus "lmInject|use" { s2 | itemAux = { aux2 | currentLocalInstance = outerTag } }


{-| Writes, when the let-bound function `localName`'s right-hand side is a
partial application of a global (`rhsPapOf`), that partial application's
member into the head set of `v` only; otherwise only counts the use. The
member does not depend on the instance.
-}
injectLocalMultiUsePap : Name -> Vars.Variable -> Engine.S -> Engine.S
injectLocalMultiUsePap localName v s0 =
    case List.head (List.filter (\e -> e.defName == localName) s0.localMulti) |> Maybe.andThen .rhsPap of
        Nothing ->
            Engine.bumpArgFlowCensus "lmInject|noLam" s0

        Just ( g, k ) ->
            case Engine.papMemberIdFor g k s0 of
                ( mid, s1 ) ->
                    Engine.bumpArgFlowCensus "lmInject|pap"
                        (LssInfer.injectSpineMemberId 1 mid v s1)


{-| Tells whether an expression is a lambda literal.
-}
isLambdaLiteral : TOpt.Expr TypeIds.MVarId -> Bool
isLambdaLiteral arg =
    case arg of
        TOpt.Function _ _ _ _ ->
            True

        TOpt.TrackedFunction _ _ _ _ ->
            True

        _ ->
            False


{-| Counts, under `lss.report`, a lambda by whether it has two or more
parameters and whether its body is itself a lambda.
-}
m2ShapeCensus : List ( Name, Can.Type TypeIds.MVarId ) -> TOpt.Expr TypeIds.MVarId -> Engine.S -> Engine.S
m2ShapeCensus params body s =
    if not s.env.lss.report then
        s

    else
        let
            nested =
                isLambdaLiteral body

            key =
                if List.length params >= 2 then
                    if nested then
                        "m2|stagedNested"

                    else
                        "m2|stagedLam"

                else if nested then
                    "m2|nestedLam"

                else
                    "m2|plainLam"
        in
        Engine.bumpArgFlowCensus key s


{-| Returns the name of the local an argument refers to when that local is a
let-bound function.
-}
localMultiArgName : TOpt.Expr TypeIds.MVarId -> Step (Maybe Name)
localMultiArgName arg s0 =
    case accessedLocalName arg of
        Just localName ->
            case Engine.isLocalMultiTarget localName s0 of
                ( isLM, s1 ) ->
                    ( if isLM then
                        Just localName

                      else
                        Nothing
                    , s1
                    )

        Nothing ->
            ( Nothing, s0 )


{-| Returns the name of a call argument that refers to a let-bound number
(`translateNumberMultiLet`), else `Nothing`.
-}
numberMultiArgName : TOpt.Expr TypeIds.MVarId -> Step (Maybe Name)
numberMultiArgName arg s0 =
    case accessedLocalName arg of
        Just localName ->
            case Engine.localVarInfo localName s0 of
                ( ( _, isNM, _ ), s1 ) ->
                    ( if isNM then
                        Just localName

                      else
                        Nothing
                    , s1
                    )

        Nothing ->
            ( Nothing, s0 )


{-| Returns the store variable a call argument is unified with: its type
loaded through the item memo, unified with what the variable environment binds
to locals in it (`enrichFromEnv`), and with the argument's own member written
into its lambda sets (`injectArgLambdaMember`).

The binding matters because the type at a local's use can be more general than
the type bound to it, for example a narrower extensible record.

-}
argUnifyVar : TOpt.Expr TypeIds.MVarId -> Step Vars.Variable
argUnifyVar arg s0 =
    case Store.loadTypeS (TOpt.typeOf arg) s0 of
        ( canVar, s1 ) ->
            case enrichFromEnv arg canVar s1 of
                s2 ->
                    case injectArgLambdaMember arg canVar s2 of
                        s3 ->
                            ( canVar, s3 )


{-| Counts, under `lss.report`, an argument whose type has arrows, by its
form and by whether its type has more arrows than the depth its form's member
injection is taken to cover (`argdeep|<form>|deep` or `|flat`).
-}
argDeepCensus : TOpt.Expr TypeIds.MVarId -> Engine.S -> Engine.S
argDeepCensus arg s =
    if not s.env.lss.report then
        s

    else
        let
            depth =
                LssInfer.canTypeArrowDepth (TOpt.typeOf arg)

            ( form, covered ) =
                case arg of
                    TOpt.Function _ params _ _ ->
                        ( "fn", List.length params )

                    TOpt.TrackedFunction _ params _ _ ->
                        ( "fn", List.length params )

                    TOpt.VarGlobal _ g _ ->
                        ( "ref", LssInfer.declaredArityOf g s )

                    TOpt.VarBox _ g _ ->
                        ( "ref", LssInfer.declaredArityOf g s )

                    TOpt.VarCycle _ home name _ ->
                        ( "ref", LssInfer.declaredArityOf (TOpt.Global home name) s )

                    TOpt.VarKernel _ _ _ _ _ ->
                        ( "kernel", 1 )

                    TOpt.Accessor _ _ _ ->
                        ( "accessor", 1 )

                    TOpt.VarLocal _ _ ->
                        ( "local", 0 )

                    TOpt.TrackedVarLocal _ _ _ ->
                        ( "local", 0 )

                    TOpt.Call _ _ _ _ ->
                        ( "call", 0 )

                    _ ->
                        ( "other", 0 )
        in
        if depth == 0 then
            s

        else if depth > covered then
            Engine.bumpArgFlowCensus ("argdeep|" ++ form ++ "|deep") s

        else
            Engine.bumpArgFlowCensus ("argdeep|" ++ form ++ "|flat") s


{-| Writes, with LSS on, the member of the let-bound function instance being
translated into `canVar`'s sets, when `name` is that function referring to
itself from inside its own right-hand side, as `helper` passing `helper` on. Any
other local is left alone.
-}
injectRetranslatingSelf : Name -> Vars.Variable -> Engine.S -> Engine.S
injectRetranslatingSelf name canVar s0 =
    if not s0.env.lss.enabled then
        s0

    else
        case s0.itemAux.retranslating of
            Just ( selfName, lam, arity ) ->
                if selfName == name then
                    Engine.bumpArgFlowCensus "lmInject|self"
                        (LssInfer.injectLambdaMemberQualified arity (Just lam) canVar s0)

                else
                    s0

            Nothing ->
                s0


{-| Writes into `canVar`'s lambda sets the member of the function value an
argument or reference is, as `injectArgLambdaMemberGo` describes, after
counting it in the `argDeepCensus`.
-}
injectArgLambdaMember : TOpt.Expr TypeIds.MVarId -> Vars.Variable -> Engine.S -> Engine.S
injectArgLambdaMember arg canVar s0 =
    injectArgLambdaMemberGo arg canVar (argDeepCensus arg s0)


{-| Writes into `canVar`'s lambda sets the member of the function value
`arg` is, by its form.

Loading a type writes no member. A call argument's `canVar` is unified with the
callee's parameter before the argument is translated, so its member is written
here and not left to that translation.

A lambda literal gets its member on the first arrows of the result spine, one
per parameter. A global, cycle member, enum or box gets its `g|` or `c|` member
on the head arrow and partial-application members (`p|`) on the arrows below it
that are within its declared arity; a global that is an alias of a kernel gets the
kernel's `k|` member at the head instead, with the `p|` members keyed by the
alias. A global or cycle member is also given its signature's sets for its other arrows
(`LssInfer.connectRefSignature`). A kernel reference gets its `k|` member at the
head only, and an accessor its `a|` member at the head only. The arrows below a
kernel's head that the kernel produces are ⊤, as is a `Debug` function, which
has no member. A local is handled by `injectRetranslatingSelf`. Anything else
gets nothing here.

-}
injectArgLambdaMemberGo : TOpt.Expr TypeIds.MVarId -> Vars.Variable -> Engine.S -> Engine.S
injectArgLambdaMemberGo arg canVar s =
    case arg of
        TOpt.Function srcLam params _ _ ->
            LssInfer.injectLambdaMemberQualified (List.length params) srcLam canVar s

        TOpt.TrackedFunction srcLam params _ _ ->
            LssInfer.injectLambdaMemberQualified (List.length params) srcLam canVar s

        TOpt.VarGlobal _ g _ ->
            -- A kernel alias gets the kernel's member: a `g|` and a `k|` member for one value would make a set of two.
            case
                case LssInfer.kernelAliasOf g s of
                    Just ( kernelPrefix, home, name ) ->
                        standaloneArgKernelMember ( kernelPrefix, home, name ) canVar s

                    Nothing ->
                        standaloneArgMember (Engine.KeyGlobal g) g canVar s
            of
                s1 ->
                    LssInfer.connectRefSignature g (TOpt.typeOf arg) canVar (LssInfer.injectPapSuccessors g canVar s1)

        TOpt.VarEnum _ g _ _ ->
            LssInfer.injectPapSuccessors g
                canVar
                (standaloneArgMember (Engine.KeyCtor g) g canVar s)

        TOpt.VarBox _ g _ ->
            LssInfer.injectPapSuccessors g
                canVar
                (standaloneArgMember (Engine.KeyCtor g) g canVar s)

        TOpt.VarCycle _ home name _ ->
            LssInfer.injectPapSuccessors (TOpt.Global home name)
                canVar
                (standaloneArgMember (Engine.KeyGlobal (TOpt.Global home name)) (TOpt.Global home name) canVar s)
                |> LssInfer.connectRefSignature (TOpt.Global home name) (TOpt.typeOf arg) canVar

        TOpt.Accessor _ field _ ->
            case Engine.memberIdFor (Engine.KeyAccessor field) (Engine.bumpArgFlowCensus "argArm|accessor" s) of
                ( mid, s1 ) ->
                    LssInfer.injectSpineMemberId 1 mid canVar s1

        TOpt.VarLocal name _ ->
            injectRetranslatingSelf name canVar s

        TOpt.TrackedVarLocal _ name _ ->
            injectRetranslatingSelf name canVar s

        TOpt.VarKernel _ kernelPrefix home name _ ->
            standaloneArgKernelMember ( kernelPrefix, home, name ) canVar (Engine.bumpArgFlowCensus "argArm|kernel" s)
                |> LssInfer.topProduced 1 canVar

        TOpt.VarDebug _ _ _ _ _ ->
            LssInfer.topProduced 0 canVar s

        _ ->
            s


{-| Joins the lambda sets of `monoType`, the type an expression was translated
at, into the store's slots of its canonical type (`LssInfer.publishValue`). A set
that `monoType` leaves unknown counts as ⊤ on an arrow whose functions come from
the value.

The type of a definition's parameter and the types of its uses come from
different occurrences of the annotation, and so can have different slots. Without
this, a use of a parameter beside another function, as in `[ p, dec ]`, could
leave `p`'s functions out of the list's set.

-}
publishType : Can.Type TypeIds.MVarId -> Mono.MonoType -> Engine.S -> Engine.S
publishType canType monoType s0 =
    if s0.env.lss.enabled && LssInfer.canTypeMentionsArrow canType then
        case Store.loadTypeS canType s0 of
            ( useVar, s1 ) ->
                case Store.monoTypeToVarS monoType s1 of
                    ( ownVar, s2 ) ->
                        LssInfer.publishValue ownVar useVar s2

    else
        s0


{-| Writes what is known of a kernel or `Debug` reference into the slots of its
type, as for a call argument (`injectArgLambdaMember`).
-}
publishRef : TOpt.Expr TypeIds.MVarId -> Can.Type TypeIds.MVarId -> Engine.S -> Engine.S
publishRef refExpr canType s0 =
    if s0.env.lss.enabled && LssInfer.canTypeMentionsArrow canType then
        case Store.loadTypeS canType s0 of
            ( useVar, s1 ) ->
                injectArgLambdaMember refExpr useVar s1

    else
        s0


{-| Writes a use of instance `ord` of the let-bound function `name`, whose type
is `canType`, into that type's slots (`sealLocalMultiUse`).
-}
publishLocalMultiUse : Name -> Int -> Can.Type TypeIds.MVarId -> Engine.S -> Engine.S
publishLocalMultiUse name ord canType s0 =
    if s0.env.lss.enabled && LssInfer.canTypeMentionsArrow canType then
        case Store.loadTypeS canType s0 of
            ( useVar, s1 ) ->
                sealLocalMultiUse name ord useVar s1

    else
        s0


{-| Writes the member of instance `ord` of the let-bound function `name` into
`v`, its loaded type (`injectLocalMultiUseMember`), and makes the other arrows
the function produces ⊤. Its right-hand side is translated after its uses, so
the functions it returns are not known here.
-}
sealLocalMultiUse : Name -> Int -> Vars.Variable -> Engine.S -> Engine.S
sealLocalMultiUse name ord v s0 =
    if s0.env.lss.enabled then
        LssInfer.topProduced (localMultiArrows name s0) v (injectLocalMultiUseMember name ord v s0)

    else
        s0


{-| Returns how many arrows of the result spine `injectLocalMultiUseMember`
writes for the let-bound function `name`: the parameters of its lambda, one for
a partial application, and none for any other right-hand side.
-}
localMultiArrows : Name -> Engine.S -> Int
localMultiArrows name s =
    case List.head (List.filter (\e -> e.defName == name) s.localMulti) of
        Just entry ->
            case ( entry.rhsLam, entry.rhsPap ) of
                ( Just ( _, arity ), _ ) ->
                    arity

                ( Nothing, Just _ ) ->
                    1

                ( Nothing, Nothing ) ->
                    0

        Nothing ->
            0


{-| Does what `sealLocalMultiUse` does for the callee type `funcVar` of a call,
given the instance just recorded.
-}
publishLocalMultiCall : Name -> Vars.Variable -> ( ( String, Mono.MonoType, Int ), Engine.S ) -> ( ( String, Mono.MonoType, Int ), Engine.S )
publishLocalMultiCall name funcVar ( ( freshName, instType, ord ), s0 ) =
    ( ( freshName, instType, ord ), sealLocalMultiUse name ord funcVar s0 )


{-| Writes a use of a name with no type in the variable environment, such as a
let-bound function inside its own right-hand side, into its type's slots: the
member `injectRetranslatingSelf` gives it, if any, and ⊤ for the other arrows
whose functions come from the value.
-}
publishSelfUse : Name -> Can.Type TypeIds.MVarId -> Engine.S -> Engine.S
publishSelfUse name canType s0 =
    if s0.env.lss.enabled && LssInfer.canTypeMentionsArrow canType then
        case Store.loadTypeS canType s0 of
            ( useVar, s1 ) ->
                let
                    named : Int
                    named =
                        case s1.itemAux.retranslating of
                            Just ( selfName, _, arity ) ->
                                if selfName == name then
                                    arity

                                else
                                    0

                            Nothing ->
                                0
                in
                LssInfer.topProduced named useVar (injectRetranslatingSelf name useVar s1)

    else
        s0


{-| Writes the standalone member under `key` for global `g` into `canVar`'s
head set only. Signature inference in `LssInfer` writes the same member at the
same depth; at different depths the two would name different sets for one
value.
-}
standaloneArgMember : Engine.MemberKey -> TOpt.Global -> Vars.Variable -> Engine.S -> Engine.S
standaloneArgMember key g canVar s =
    case Engine.standaloneMemberIdFor key g s of
        ( mid, s1 ) ->
            LssInfer.injectSpineMemberId 1 mid canVar s1


{-| Writes the kernel member of kernel `k` into `canVar`'s head set only. A
kernel member is never put on inner arrows, as in `LssInfer`.
-}
standaloneArgKernelMember : ( Name, Name, Name ) -> Vars.Variable -> Engine.S -> Engine.S
standaloneArgKernelMember k canVar s =
    case Engine.kernelMemberIdFor k s of
        ( mid, s1 ) ->
            LssInfer.injectSpineMemberId 1 mid canVar s1


{-| Unifies a call's result with the call's type (`unifyResultWithExpected`)
and then writes the partial-application member, if any (`injectPapMember`).
The order matters: the member must go into the result variables the call's
type has been unified with.
-}
unifyResultThenInjectPap : Vars.Variable -> Int -> Can.Type TypeIds.MVarId -> TOpt.Global -> Engine.S -> Engine.S
unifyResultThenInjectPap funcVar argCount callCanType global s0 =
    case unifyResultWithExpected funcVar argCount callCanType s0 of
        s1 ->
            injectPapMember global funcVar argCount s1


{-| Writes, with LSS on, the member of a partial application into the result
of a call that supplies `argCount` arguments to `global`, fewer than its
declared arity.

A partial application is not the global itself: it is the global with
`argCount` arguments already bound. It therefore gets a member of its own,
`p|<global>|<argCount>`, registered as a partial application, and never the
global's `g|` or `k|` member, which would say that nothing is bound yet.
`devirtDirectTarget` never acts on a `p|` member, but it still counts as a
member, so a branch join that meets a partial application has a set of two
rather than a wrong set of one.

The member goes on the head arrow of the call's result. Each arrow deeper is a
partial application with one more argument bound, so it gets
`p|<global>|<argCount + i>` (`LssInfer.injectPapSuccessorsFrom`). Nothing is
written, and the case is counted, when the callee's type has fewer than
`argCount` arrows. A saturated or over-applied call is left alone.

-}
injectPapMember : TOpt.Global -> Vars.Variable -> Int -> Engine.S -> Engine.S
injectPapMember global funcVar argCount s0 =
    if not s0.env.lss.enabled then
        s0

    else
        let
            declared =
                LssInfer.declaredArityOf global s0
        in
        if declared <= argCount then
            s0

        else
            case resultVarAfter funcVar argCount s0 of
                ( Nothing, s1 ) ->
                    Engine.bumpArgFlowCensus "papInject|opaque" s1

                ( Just residualVar, s1 ) ->
                    let
                        residualDepth =
                            declared - argCount

                        s2 =
                            Engine.bumpArgFlowCensus "papInject|pap" s1

                        s3 =
                            if residualDepth > 1 && s2.env.lss.report then
                                Engine.bumpArgFlowCensus
                                    ("papInject|deep|d" ++ String.fromInt residualDepth)
                                    s2

                            else
                                s2
                    in
                    case Engine.papMemberIdFor global argCount s3 of
                        ( mid, s3a ) ->
                            LssInfer.injectPapSuccessorsFrom global
                                (argCount + 1)
                                residualVar
                                (LssInfer.injectSpineMemberId 1 mid residualVar s3a)


{-| Returns the member id for arrow depth `d` of global `g`'s own type.

At depth 0 it is the kernel's `k|` member for an alias of a kernel, the `c|`
member for a constructor or box, and otherwise the global's member: the ground
id from `groundKey` when one is given, else `g|`. At depth `d` greater than 0 it
is the partial-application member `p|<g>|<d>`. An enum, effect manager or port
node, or a global with no node, has no member at depth 0 (`Nothing`).

-}
memberIdForDepth : TOpt.Global -> Int -> Maybe (() -> Hashed Mono.MonoType) -> Step (Maybe Int)
memberIdForDepth g d groundKey s0 =
    if d > 0 then
        case Engine.papMemberIdFor g d s0 of
            ( mid, s1 ) ->
                ( Just mid, s1 )

    else
        case LssInfer.kernelAliasOf g s0 of
            Just ( kernelPrefix, home, name ) ->
                case Engine.kernelMemberIdFor ( kernelPrefix, home, name ) s0 of
                    ( mid, s1 ) ->
                        ( Just mid, s1 )

            Nothing ->
                case Engine.ifaceOf g s0.env of
                    Just (Engine.There (TOpt.Ctor _ _ _)) ->
                        case Engine.standaloneMemberIdFor (Engine.KeyCtor g) g s0 of
                            ( mid, s1 ) ->
                                ( Just mid, s1 )

                    Just (Engine.There (TOpt.Box _)) ->
                        case Engine.standaloneMemberIdFor (Engine.KeyCtor g) g s0 of
                            ( mid, s1 ) ->
                                ( Just mid, s1 )

                    Just (Engine.There TOpt.Manager) ->
                        ( Nothing, s0 )

                    Just (Engine.There (TOpt.Enum _ _)) ->
                        -- An enum is not a function, so its type has no head arrow to stamp.
                        ( Nothing, s0 )

                    Just (Engine.There (TOpt.PortIncoming _)) ->
                        ( Nothing, s0 )

                    Just (Engine.There (TOpt.PortOutgoing _)) ->
                        ( Nothing, s0 )

                    Just _ ->
                        case groundKey of
                            Just groundKeyOf ->
                                -- The same key the definition's root lambda is minted under, so both give one id.
                                let
                                    ( mid, table1, next1 ) =
                                        Engine.groundStandaloneMemberIdFor g (groundKeyOf ()) s0.lssMemberTable s0.nextMemberId
                                in
                                ( Just mid, { s0 | lssMemberTable = table1, nextMemberId = next1 } )

                            Nothing ->
                                case Engine.standaloneMemberIdFor (Engine.KeyGlobal g) g s0 of
                                    ( mid, s1 ) ->
                                        ( Just mid, s1 )

                    Nothing ->
                        ( Nothing, s0 )


{-| Returns a demanded type for global `g` with, under LSS, `g`'s own members
written on the leading arrows of its result spine. With LSS off the type is
returned unchanged.

A value of `g`'s type demanded for `g` is `g` itself, so its head arrow can
only hold `g`, and each arrow below it, up to `g`'s declared arity, can only
hold `g` partially applied. The head arrow gets the kernel's `k|` member when
`g` is an alias of a kernel, the `c|` member when `g` is a constructor or box,
and otherwise `g`'s own member, minted under the key of the demand with
its sets widened. The arrow at depth `d` below it gets the partial-application
member `p|<g>|<d>`.

Arrows past the declared arity belong to whatever the body returns. When `g`
takes no function, at any stage, and its final result has none in it, they lose
their sets: what the body returns follows from the body alone, so a set there
says only what the user of `g` puts beside it, as in `if c then g n else h`, and
would make another specialization of `g` for each such company. Callers know the
functions `g` returns from its signature. When a later stage takes a function,
the arrows are not touched, as the sets on that function are for the body to use.

The declared arity is `LssInfer.declaredArityOf`, which is 1 for a definition
with no parameters, so its head arrow is stamped too. Whatever an arrow had is
replaced by the one-member set. It can have had more members when `g` stands
beside other functions, as in `[ f, g ]`: they say what the list holds, not what
`g` is, and would make `g`'s key depend on them. A global that has no member
(`memberIdForDepth`) has its type returned unstamped.

-}
stampSelfSpine : TOpt.Global -> Mono.MonoType -> Step Mono.MonoType
stampSelfSpine g monoType s0 =
    if not s0.env.lss.enabled then
        ( monoType, s0 )

    else
        let
            -- Deferred: widening and normalizing the type cost a walk, and only the head arrow
            -- of a plain global reads the key.
            groundKey =
                Just (\() -> Engine.specWidenedKeyOf (Mono.widenSets monoType))

            arity =
                LssInfer.declaredArityOf g s0
        in
        stampSpineGo g
            groundKey
            arity
            0
            (LambdaFacts.widenResult arity monoType)
            s0


{-| Stamps the arrows of `monoType`'s result spine from depth `d` up to
`arity`, for `stampSelfSpine`. Where a depth has no member, that arrow and the
ones below it are left as they are; only depth 0 can lack one.
-}
stampSpineGo : TOpt.Global -> Maybe (() -> Hashed Mono.MonoType) -> Int -> Int -> Mono.MonoType -> Step Mono.MonoType
stampSpineGo g groundKey arity d monoType s0 =
    if d >= arity then
        ( monoType, s0 )

    else
        case monoType of
            Mono.MFunction anno args ret ->
                case
                    memberIdForDepth g
                        d
                        (if d == 0 then
                            groundKey

                         else
                            Nothing
                        )
                        s0
                of
                    ( Nothing, s1 ) ->
                        ( monoType, Engine.bumpArgFlowCensus "regid|noId" s1 )

                    ( Just mid, s1 ) ->
                        let
                            s2 =
                                Engine.bumpArgFlowCensus
                                    (if anno == Mono.LSet [ mid ] then
                                        "regid|alreadySet"

                                     else
                                        "regid|stamped"
                                    )
                                    s1
                        in
                        case stampSpineGo g groundKey arity (d + 1) (Hash.value ret) s2 of
                            ( ret2, s3 ) ->
                                ( Mono.mFunction (Mono.LSet [ mid ]) (List.map Hash.value args) ret2, s3 )

            _ ->
                ( monoType, s0 )


{-| Enqueues a spec of `global` at `monoType` after stamping the global's own
members on it (`stampSelfSpine`), so that the demand carries them.
-}
enqueueSpecStamped : TOpt.Global -> Mono.MonoType -> Engine.S -> ( Mono.SpecId, Engine.S )
enqueueSpecStamped global monoType s0 =
    case stampSelfSpine global monoType s0 of
        ( stamped, s1 ) ->
            case Engine.enqueueSpec MonoKeys.reservedFor (toptToMonoGlobal global) stamped s1 of
                ( specId, s2 ) ->
                    ( specId, s2 )


{-| Counts, under `lss.report`, a type taken from the variable environment by
`enrichFromEnv`, by whether it has any lambda-set members (`enrich|withSets`)
or none (`enrich|bare`).
-}
enrichCensusRow : Mono.MonoType -> Engine.S -> Engine.S
enrichCensusRow boundType s =
    if not s.env.lss.report then
        s

    else if List.isEmpty (Mono.collectAnnoMembers boundType) then
        Engine.bumpArgFlowCensus "enrich|bare" s

    else
        Engine.bumpArgFlowCensus "enrich|withSets" s


{-| Returns a store variable for the type bound to a local, which `boundType` is in the
variable environment.

A `MonoType` cannot say that a record may have more fields, so an open type bound by a
destructuring is loaded from the destructor's canonical type, which can. With
`let ( get, _ ) = ( .a, 1 ) in get { a = 1, b = 2 }`, `boundType` would close the record of
`get` at the one field `a`.

-}
boundTypeVar : Name -> Mono.MonoType -> Engine.S -> ( Vars.Variable, Engine.S )
boundTypeVar localName boundType s =
    case ( Mono.containsAnyMVar boundType, Dict.get localName s.derivedDestructors ) of
        ( True, Just destructorType ) ->
            Store.loadTypeS destructorType s

        _ ->
            Store.monoTypeToVarS boundType s


{-| Unifies, best effort, `canVar` (the loaded type of `arg`) with types the
variable environment gives the locals `arg` is made of.

A reference to a local is unified with the type bound to it. A tuple literal
is followed into its elements. With LSS on, a field access on a local record is
unified with that field's type in the record's bound type. A let-bound
function is never used, because its binding holds only its declared type,
which could block the more specific type the call gives it. Where the use's
type is ground and has no arrow, nothing is unified, since it could receive
nothing.

-}
enrichFromEnv : TOpt.Expr TypeIds.MVarId -> Vars.Variable -> Engine.S -> Engine.S
enrichFromEnv arg canVar s0 =
    case accessedLocalName arg of
        Just localName ->
            case Engine.isLocalMultiTarget localName s0 of
                ( isLM, s1 ) ->
                    if isLM then
                        Engine.bumpArgFlowCensus "enrich|localMulti" s1

                    else
                        case Engine.lookupVar localName s1 of
                            ( maybeBound, s2 ) ->
                                case maybeBound of
                                    Just boundType ->
                                        if Store.groundNoArrowWith s2.monoMemo.aliasMemo (TOpt.typeOf arg) then
                                            enrichCensusRow boundType s2

                                        else
                                            case boundTypeVar localName boundType s2 of
                                                ( boundVar, s3 ) ->
                                                    unifyStepBestEffort canVar boundVar (enrichCensusRow boundType s3)

                                    Nothing ->
                                        Engine.bumpArgFlowCensus "enrich|unbound" s2

        Nothing ->
            case arg of
                TOpt.Tuple _ a b rest _ ->
                    if Store.groundNoArrowWith s0.monoMemo.aliasMemo (TOpt.typeOf arg) then
                        s0

                    else
                        case Engine.liftIO (UF.get canVar) s0 of
                            ( desc, s1 ) ->
                                case desc.content of
                                    Vars.Structure (Vars.Tuple1 pa pb pRest) ->
                                        case enrichFromEnv a pa s1 of
                                            s2 ->
                                                case enrichFromEnv b pb s2 of
                                                    s3 ->
                                                        List.foldl
                                                            (\( e, pt ) sAcc -> enrichFromEnv e pt sAcc)
                                                            s3
                                                            (List.map2 Tuple.pair (Maybe.toList rest) (Maybe.toList pRest))

                                    _ ->
                                        s1

                TOpt.Access record _ fieldName _ ->
                    case accessedLocalName record of
                        Just rname ->
                            if not s0.env.lss.enabled then
                                s0

                            else
                                case Engine.isLocalMultiTarget rname s0 of
                                    ( isLM, s1 ) ->
                                        if isLM then
                                            Engine.bumpArgFlowCensus "enrich|access|localMulti" s1

                                        else
                                            case Engine.lookupVar rname s1 of
                                                ( Just (Mono.MRecord fields), s2 ) ->
                                                    case Dict.get fieldName fields of
                                                        Just fieldType ->
                                                            if Store.groundNoArrowWith s2.monoMemo.aliasMemo (TOpt.typeOf arg) then
                                                                Engine.bumpArgFlowCensus "enrich|access|ofLocal" s2

                                                            else
                                                                case Store.monoTypeToVarS (Hash.value fieldType) s2 of
                                                                    ( fieldVar, s3 ) ->
                                                                        unifyStepBestEffort canVar fieldVar (Engine.bumpArgFlowCensus "enrich|access|ofLocal" s3)

                                                        Nothing ->
                                                            Engine.bumpArgFlowCensus "enrich|access|noField" s2

                                                ( _, s2 ) ->
                                                    Engine.bumpArgFlowCensus "enrich|access|noRecord" s2

                        Nothing ->
                            s0

                _ ->
                    s0


{-| Returns the type of a kernel referred to without being called, as in
`eq = Utils.equal`. The type is loaded through the item memo, not
instantiated afresh, so it sees what the enclosing definition's demand made of
its variables; it is then read back as `deriveKernelAbiTypeWith` describes.
-}
deriveKernelAbiTypeRef : ( String, String, String ) -> Can.Type TypeIds.MVarId -> Step Mono.MonoType
deriveKernelAbiTypeRef kernelId canFuncType =
    deriveKernelAbiTypeWith kernelId canFuncType (Store.loadTypeS canFuncType)


{-| Returns a kernel's type as code generation needs it, from the store
variable `funcVarStep` produces.

The kernel's lambda sets are poisoned or kept by its facts
(`poisonKernelArrowsThen`), and the variable is read back. What happens next
depends on the kernel's ABI mode (`KernelAbi.deriveKernelAbiMode`). In
substitution mode the read-back type is the answer. In preserved-variables
mode, a kernel that selects its implementation by the types it is called at
keeps the read-back type when it has no type variable, and otherwise keeps it
with its `CEcoValue` variables renamed to new ids; a kernel in
`KernelAbiFacts.boxedAbiKernels` does so only when the read-back type has the
boxed type's top-level ABI (`KernelAbi.sameTopLevelAbi`). Any other kernel takes its
type from its canonical type with the variables preserved, again with
`CEcoValue` variables renamed.

The renaming is needed because a variable id can be shared with other work
items, and a `number` constraint recorded against it elsewhere would make
pruning close the variable to `Int`, giving an unboxed parameter to a kernel
that expects a boxed value. A new id keeps the position boxed. `number`
variables are not renamed.

-}
deriveKernelAbiTypeWith : ( String, String, String ) -> Can.Type TypeIds.MVarId -> Step Vars.Variable -> Step Mono.MonoType
deriveKernelAbiTypeWith kernelId canFuncType funcVarStep s0 =
    case deriveKernelAbiTypeKeeping kernelId canFuncType (\sx -> Tuple.mapFirst (\v -> ( v, () )) (funcVarStep sx)) s0 of
        ( ( monoType, () ), s1 ) ->
            ( monoType, s1 )


{-| Does `deriveKernelAbiTypeWith`, also returning what `funcVarStep` gives
alongside the kernel's loaded variable.
-}
deriveKernelAbiTypeKeeping : ( String, String, String ) -> Can.Type TypeIds.MVarId -> Step ( Vars.Variable, x ) -> Step ( Mono.MonoType, x )
deriveKernelAbiTypeKeeping kernelId canFuncType funcVarStep s0 =
    let
        abiKey =
            case kernelId of
                ( _, home, name ) ->
                    ( home, name )
    in
    case funcVarStep s0 of
        ( ( funcVar0, kept ), sA ) ->
            case poisonKernelArrowsThen kernelId canFuncType funcVar0 sA of
                ( funcVar, sB ) ->
                    case Store.zonkToMono funcVar sB of
                        ( monoAfterSubst, sC ) ->
                            case currentMVarEnv canFuncType sC of
                                ( mvarEnv, sD ) ->
                                    case KernelAbi.deriveKernelAbiMode abiKey canFuncType of
                                        KernelAbi.UseSubstitution ->
                                            ( ( monoAfterSubst, kept ), sD )

                                        KernelAbi.PreserveVars ->
                                            let
                                                keepsReadBack =
                                                    EverySet.member KernelAbiFacts.comparePair abiKey KernelAbiFacts.suffixSelectingKernels
                                                        && (not (EverySet.member KernelAbiFacts.comparePair abiKey KernelAbiFacts.boxedAbiKernels)
                                                                || KernelAbi.sameTopLevelAbi monoAfterSubst (Tuple.first (KernelAbi.canTypeToMonoType_preserveVars mvarEnv canFuncType))
                                                           )
                                            in
                                            if keepsReadBack && not (Mono.containsAnyMVar monoAfterSubst) then
                                                ( ( monoAfterSubst, kept ), sD )

                                            else if keepsReadBack then
                                                -- The read-back type keeps the shape the suffix is selected by.
                                                let
                                                    ( abi2, nextId2 ) =
                                                        KernelAbi.remapEcoVarsFresh sD.nextMVarId monoAfterSubst
                                                in
                                                ( ( abi2, kept ), { sD | nextMVarId = nextId2 } )

                                            else
                                                let
                                                    ( abiType, env1 ) =
                                                        KernelAbi.canTypeToMonoType_preserveVars mvarEnv canFuncType

                                                    ( finalAbi, nextId2 ) =
                                                        KernelAbi.remapEcoVarsFresh env1.nextId abiType
                                                in
                                                ( ( finalAbi, kept ), { sD | nextMVarId = nextId2 } )


{-| Applies, with LSS on, a kernel's lambda-set policy from `KernelSetFacts`
to the kernel's loaded type `funcVar`, and returns `funcVar`.

A kernel with no fact has every set in its type poisoned (made ⊤). A
`TypeFaithful` license that applies to `canFuncType` leaves every set as it is;
one that does not apply poisons everything. A `Positional` row poisons the
parameters marked `PSFOpaque` and the result, and leaves the `PSFApplies`
parameters alone; when the type has fewer arrows than the row has parameters,
everything is poisoned.

At a call this runs after the parameters were unified with the arguments, so a
poison reaches the argument's own sets, and a set left alone carries what the
caller put there into the read-back type. Under `lss.report`, a license that
does not apply is also counted (`recordRefusedLicense`).

-}
poisonKernelArrowsThen : ( String, String, String ) -> Can.Type TypeIds.MVarId -> Vars.Variable -> Step Vars.Variable
poisonKernelArrowsThen ( kPrefix, kHome, kName ) canFuncType funcVar s0 =
    let
        s =
            if s0.env.lss.report then
                recordRefusedLicense ( kPrefix, kHome, kName ) canFuncType s0

            else
                s0
    in
    if s.env.lss.enabled then
        case KernelSetFacts.factFor kPrefix kHome kName of
            Nothing ->
                case Store.poisonArrowSets funcVar s of
                    s1 ->
                        ( funcVar, Engine.bumpWidenedByKernel s1 )

            Just (KernelSetFacts.TypeFaithful license) ->
                if not (KernelSetFacts.licenseApplies (Engine.isScalarVar s) license canFuncType) then
                    -- Left alone, the caller's members would stand in a set the kernel may not honour.
                    case Store.poisonArrowSets funcVar s of
                        s1 ->
                            ( funcVar, Engine.bumpWidenedByKernel s1 )

                else
                    ( funcVar, Engine.bumpKernelLicensed s )

            Just (KernelSetFacts.Positional plan) ->
                case poisonKernelPerParam plan.params funcVar s of
                    ( maybeResVar, s1 ) ->
                        case maybeResVar of
                            Nothing ->
                                case Store.poisonArrowSets funcVar s1 of
                                    s2 ->
                                        ( funcVar, Engine.bumpWidenedByKernel s2 )

                            Just resVar ->
                                case Store.poisonArrowSets resVar s1 of
                                    s2 ->
                                        ( funcVar, Engine.bumpKernelFactHit (Engine.bumpWidenedByKernel s2) )

    else
        ( funcVar, s )


{-| Walks a kernel type's arrows one per entry of `flows`, poisoning the sets
of each `PSFOpaque` parameter. Returns the remaining result variable, or
`Nothing` when the type runs out of arrows first.
-}
poisonKernelPerParam : List KernelSetFacts.ParamSetFlow -> Vars.Variable -> Step (Maybe Vars.Variable)
poisonKernelPerParam flows v s0 =
    case flows of
        [] ->
            ( Just v, s0 )

        flow :: rest ->
            case Engine.liftIO (UF.get v) s0 of
                ( desc, s1 ) ->
                    case Store.arrowParts desc.content of
                        Nothing ->
                            ( Nothing, s1 )

                        Just ( pParam, pRest ) ->
                            case flow of
                                KernelSetFacts.PSFOpaque ->
                                    case Store.poisonArrowSets pParam s1 of
                                        s2 ->
                                            poisonKernelPerParam rest pRest s2

                                KernelSetFacts.PSFApplies ->
                                    poisonKernelPerParam rest pRest s1


{-| Loads a type as a fresh instantiation whose type variables share nothing
with the rest of the item (`Store.loadTypeIsolated`). The new variables stay
in the item's store.
-}
instantiate : Can.Type TypeIds.MVarId -> Engine.S -> ( Vars.Variable, Engine.S )
instantiate canType =
    Store.loadTypeIsolated canType


{-| Notes the type that the `let`-bound name `name` has where it is bound (see `instantiateUse`),
until that `let` ends (`Engine.closeBinding`).
-}
withBoundType : Name -> Can.Type TypeIds.MVarId -> Engine.S -> Engine.S
withBoundType name tipe s =
    let
        aux =
            s.itemAux
    in
    { s | itemAux = { aux | boundTypes = Dict.insert name tipe aux.boundTypes } }


{-| Loads the type of `use`, a reference to a let-bound function or number, as `instantiate` does. A
type variable that the bound value's own type has too is one of an enclosing definition, and stays
the item's: in

    f : List a -> Int
    f list =
        let
            get _ =
                List.head list
        in
        count get

the call of `count` does not say what `a` is, but `f` does.

-}
instantiateUse : TOpt.Expr TypeIds.MVarId -> Engine.S -> ( Vars.Variable, Engine.S )
instantiateUse use s =
    let
        useType =
            TOpt.typeOf use

        boundType name =
            case Dict.get name s.localCanTypes of
                Just t ->
                    Just t

                Nothing ->
                    Dict.get name s.itemAux.boundTypes
    in
    case accessedLocalName use |> Maybe.andThen boundType of
        Just defType ->
            let
                own =
                    List.map Engine.mvarIdKey (TypeSubst.collectMVarIds defType [])
            in
            Store.loadTypeOfUse (List.filter (\v -> List.member (Engine.mvarIdKey v) own) (TypeSubst.collectMVarIds useType [])) useType s

        Nothing ->
            instantiate useType s


{-| Instantiates a global's type afresh, as `instantiate` does, and with LSS
on applies the global's signature facts to the new arrows
(`LssInfer.instantiateWithSignature`).
-}
instantiateLss : TOpt.Global -> Can.Type TypeIds.MVarId -> Engine.S -> ( Vars.Variable, Engine.S )
instantiateLss global funcCanType s =
    if s.env.lss.enabled then
        LssInfer.instantiateWithSignature global funcCanType s

    else
        instantiate funcCanType s


{-| Unifies two variables without ever failing the build. When the
unification fails, the store is put back as it was; the rest of the state is
kept, as in `Store.unifyBestEffortStoreS`.
-}
unifyBestEffortS : Vars.Variable -> Vars.Variable -> Engine.S -> Engine.S
unifyBestEffortS v1 v2 s =
    case Store.unifyStep v1 v2 s of
        ( True, s1 ) ->
            s1

        ( False, s1 ) ->
            { s1 | store = s.store }


{-| Does what `unifyBestEffortS` does.
-}
unifyStepBestEffort : Vars.Variable -> Vars.Variable -> Engine.S -> Engine.S
unifyStepBestEffort v1 v2 s =
    unifyBestEffortS v1 v2 s


{-| Returns a short text rendering of a canonical type, used in crash
messages and census keys.
-}
canKind : Can.Type TypeIds.MVarId -> String
canKind canType =
    case canType of
        Can.TVar _ ->
            "var"

        Can.TLambda _ a b ->
            "(" ++ canKind a ++ "->" ++ canKind b ++ ")"

        Can.TType _ name args ->
            name
                ++ (if List.isEmpty args then
                        ""

                    else
                        "<" ++ String.join "," (List.map canKind args) ++ ">"
                   )

        Can.TRecord _ _ ->
            "record"

        Can.TUnit ->
            "unit"

        Can.TTuple _ _ _ ->
            "tuple"

        Can.TAlias _ name _ _ ->
            "alias:" ++ name


{-| Unifies, best effort, what remains of a callee's type after `argCount`
arrows with the call's type, so that a callee whose result type is
polymorphic learns it from the call. Does nothing when the callee's type runs
out of arrows.
-}
unifyResultWithExpected : Vars.Variable -> Int -> Can.Type TypeIds.MVarId -> Engine.S -> Engine.S
unifyResultWithExpected funcVar argCount callCanType s0 =
    case resultVarAfter funcVar argCount s0 of
        ( Just resultVar, s1 ) ->
            case Store.loadTypeS callCanType s1 of
                ( expectedVar, s2 ) ->
                    unifyStepBestEffort resultVar expectedVar s2

        ( Nothing, s1 ) ->
            s1


{-| Returns the store variable left after `n` arrows of `funcVar`, or
`Nothing` when it has fewer arrows. Each arrow passed is counted as applied
(`noteAppliedS`).
-}
resultVarAfter : Vars.Variable -> Int -> Engine.S -> ( Maybe Vars.Variable, Engine.S )
resultVarAfter funcVar n s0 =
    if n <= 0 then
        ( Just funcVar, s0 )

    else
        case Engine.liftIO (UF.get funcVar) s0 of
            ( desc, s1 ) ->
                case Store.arrowParts desc.content of
                    Just ( _, pRest ) ->
                        resultVarAfter pRest (n - 1) (noteAppliedS desc.content s1)

                    Nothing ->
                        ( Nothing, s1 )


{-| Counts an application of an arrow in the census, as `LssInfer.noteApplied`
does.
-}
noteAppliedS : Vars.Content -> Engine.S -> Engine.S
noteAppliedS =
    LssInfer.noteApplied


{-| Returns a type-variable environment for the `KernelAbi` helpers to convert
`canType` in, starting at the engine's next variable id and holding only the
static super-class table. `number` constraints recorded during specialization
are left out, so another item's constraint cannot make a kernel's variable a
`number`.
-}
currentMVarEnv : Can.Type TypeIds.MVarId -> Step State.MVarEnv
currentMVarEnv canType =
    \s -> ( State.initMVarEnv s.nextMVarId (Engine.classesFor canType s.env), s )



-- ====== RECORDS ======


{-| Returns the record type whose fields have the types of the given
translated expressions.
-}
recordTypeFromFields : List ( Name, Mono.MonoExpr ) -> Mono.MonoType
recordTypeFromFields fields =
    Mono.mRecord (List.foldl (\( name, me ) acc -> Dict.insert name (Mono.typeOf me) acc) Dict.empty fields)


{-| Returns the type of a field access, choosing between the access's
classified type and the field's type in the translated record's type.

The field's type is used when the classified type still has a type variable,
or when both are records and the classified one has a strict subset of the
field's fields (a narrower extensible-record view; the record's own type
decides the layout). When `overlay` is set and the two have the same layout,
the classified type is given the field type's lambda sets. Otherwise, or when
the record type has no such field, the classified type is kept.

-}
refineAccessType : Bool -> Mono.MonoType -> Mono.MonoType -> Name -> Mono.MonoType
refineAccessType overlay classified recordType fieldName =
    case recordType of
        Mono.MRecord fields ->
            case Maybe.map Hash.value (Dict.get fieldName fields) of
                Just fieldType ->
                    if Mono.containsAnyMVar classified then
                        fieldType

                    else if recordKeySubset classified fieldType then
                        fieldType

                    else if overlay && Mono.eqLayout classified fieldType then
                        Mono.overlayAnnotations classified fieldType

                    else
                        classified

                Nothing ->
                    classified

        _ ->
            classified


{-| Tells whether two types differ, but only in their lambda sets or where one
has `Int` or `Float` and the other has the other or a `number` variable. The
latter is what a classified type looks like when a shared `number` variable was
made `Float` by another use. Types equal under `Mono.eqModuloTopLabel` do not
differ.
-}
numericLeafOnlyDiff : Mono.MonoType -> Mono.MonoType -> Bool
numericLeafOnlyDiff a b =
    if Mono.eqModuloTopLabel a b then
        False

    else
        sameShapeModuloNumeric a b


{-| Tells whether two types have the same structure, where `Int`, `Float` and a
`number` variable each match the other two. Two leaves of one kind, two `number`
variables among them, are compared with `==`. Lambda sets are ignored.
-}
sameShapeModuloNumeric : Mono.MonoType -> Mono.MonoType -> Bool
sameShapeModuloNumeric a b =
    case ( a, b ) of
        ( Mono.MInt, Mono.MFloat ) ->
            True

        ( Mono.MFloat, Mono.MInt ) ->
            True

        ( Mono.MVar _ Mono.CNumber, Mono.MInt ) ->
            True

        ( Mono.MVar _ Mono.CNumber, Mono.MFloat ) ->
            True

        ( Mono.MInt, Mono.MVar _ Mono.CNumber ) ->
            True

        ( Mono.MFloat, Mono.MVar _ Mono.CNumber ) ->
            True

        ( Mono.MFunction _ args1 r1, Mono.MFunction _ args2 r2 ) ->
            allPairs sameShapeModuloNumericHashed args1 args2 && sameShapeModuloNumeric (Hash.value r1) (Hash.value r2)

        ( Mono.MList e1, Mono.MList e2 ) ->
            sameShapeModuloNumeric (Hash.value e1) (Hash.value e2)

        ( Mono.MTuple es1, Mono.MTuple es2 ) ->
            allPairs sameShapeModuloNumericHashed (Mono.tupleToList es1) (Mono.tupleToList es2)

        ( Mono.MCustom h1 n1 args1, Mono.MCustom h2 n2 args2 ) ->
            h1 == h2 && n1 == n2 && allPairs sameShapeModuloNumericHashed args1 args2

        ( Mono.MRecord f1, Mono.MRecord f2 ) ->
            (Dict.size f1 == Dict.size f2)
                && Dict.foldl
                    (\name t1 ok ->
                        ok
                            && (case Dict.get name f2 of
                                    Just t2 ->
                                        sameShapeModuloNumericHashed t1 t2

                                    Nothing ->
                                        False
                               )
                    )
                    True
                    f1

        _ ->
            a == b


{-| Does what `sameShapeModuloNumeric` does for two child types.
-}
sameShapeModuloNumericHashed : Hashed Mono.MonoType -> Hashed Mono.MonoType -> Bool
sameShapeModuloNumericHashed a b =
    sameShapeModuloNumeric (Hash.value a) (Hash.value b)


{-| Tells whether `f` holds for every pair of elements at the same position;
`False` when the lists differ in length. Stops at the first pair that fails.
-}
allPairs : (a -> b -> Bool) -> List a -> List b -> Bool
allPairs f xs ys =
    case ( xs, ys ) of
        ( [], [] ) ->
            True

        ( x :: restX, y :: restY ) ->
            f x y && allPairs f restX restY

        _ ->
            False


{-| Tells whether both types are records and `narrow`'s fields are a strict
subset of `full`'s.
-}
recordKeySubset : Mono.MonoType -> Mono.MonoType -> Bool
recordKeySubset narrow full =
    case ( narrow, full ) of
        ( Mono.MRecord nf, Mono.MRecord ff ) ->
            Dict.size nf < Dict.size ff && List.all (\k -> Dict.member k ff) (Dict.keys nf)

        _ ->
            False


{-| Translates a record update. Its type is the classified type with the
translated record's fields added where the classified type lacks them
(`unionRecordTypes`).
-}
translateUpdate : TOpt.Expr TypeIds.MVarId -> DMap.Dict String (A.Located Name) (TOpt.Expr TypeIds.MVarId) -> Can.Type TypeIds.MVarId -> Step Mono.MonoExpr
translateUpdate record updates canType s0 =
    case classifyAs Mono.tkClassLet canType s0 of
        ( monoType, s1 ) ->
            case translate record s1 of
                ( monoRecord, s2 ) ->
                    case
                        Engine.foldlS
                            (\( locName, updateExpr ) acc sx ->
                                case translate updateExpr sx of
                                    ( me, sx1 ) ->
                                        ( ( A.toValue locName, me ) :: acc, sx1 )
                            )
                            []
                            (DMap.toList updates)
                            s2
                    of
                        ( monoUpdatesRev, s3 ) ->
                            let
                                recordMonoType =
                                    Mono.typeOf monoRecord

                                resultMonoType =
                                    unionRecordTypes monoType recordMonoType
                            in
                            ( Mono.MonoRecordUpdate monoRecord monoUpdatesRev resultMonoType, s3 )


{-| Returns the record type with the fields of `classified`, plus those of
`recordType` it lacks; a field in both keeps `classified`'s type. When either
is not a record, returns `classified`.
-}
unionRecordTypes : Mono.MonoType -> Mono.MonoType -> Mono.MonoType
unionRecordTypes classified recordType =
    case ( classified, recordType ) of
        ( Mono.MRecord resultFields, Mono.MRecord recordFields ) ->
            Mono.mRecord (Dict.map (\_ t -> Hash.value t) (Dict.union resultFields recordFields))

        ( Mono.MRecord _, _ ) ->
            classified

        _ ->
            classified



-- ====== LET ======


{-| Translates a `let` with one definition.

A definition of function type, or of a type that contains a function and has
a free type variable, is translated once per type it is used at
(`translateLocalMultiLet`). A definition of an unresolved `number` type is
handled by `translateNumberMultiLet`. A value whose type the definition leaves
open, such as `{ a = Nothing }`, is translated once per type it is used at where
its uses allow it (`translateOpenLet`). Any other value is translated once
(`translateValueLet`).

A tail-recursive definition is translated after the `let` body, so that the
body's uses record the types it is used at. Used at one type or none, it is
translated once under its own name (`translateTailDefSingle`); used at two or
more, once per type (`translateTailDefInstances`).

-}
translateLet : TOpt.Grouping -> TOpt.Def TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId -> Can.Type TypeIds.MVarId -> Step Mono.MonoExpr
translateLet grouping def body letCanType sTop =
    case groupOf grouping def body sTop of
        Just ( members, groupBody ) ->
            translateGroup members groupBody letCanType sTop

        Nothing ->
            translateLetAlone def body letCanType sTop


{-| Translates a `let` whose definition does not belong to a group of functions that call one
another and are used at several types.
-}
translateLetAlone : TOpt.Def TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId -> Can.Type TypeIds.MVarId -> Step Mono.MonoExpr
translateLetAlone def body letCanType sTop =
    case def of
        TOpt.Def region name defBody defCanType ->
            if opensNames name defCanType body sTop then
                translateOpenDestructuring name defBody defCanType body letCanType sTop

            else if isFunctionType defCanType || (typeContainsCanLambda defCanType && KernelAbiFacts.hasAnyFreeVar defCanType) then
                translateLocalMultiLet name defBody body letCanType sTop

            else
                case isNumberMultiEligible defCanType sTop of
                    ( eligible, s1 ) ->
                        if eligible then
                            translateNumberMultiLet name defBody body letCanType s1

                        else if mayBeOpen defCanType s1 then
                            translateOpenLet (letKey region name) name defBody defCanType body letCanType s1

                        else
                            translate defBody s1 |> translateValueLet name defCanType body letCanType

        TOpt.TailDef _ name typedArgs tailBody defCanType _ ->
            case
                Engine.withLocalMulti Nothing
                    Nothing
                    name
                    (\sp ->
                        case classifyAs Mono.tkClassLet defCanType sp of
                            ( declType, s1 ) ->
                                Engine.scoped (\sx -> translate body (Engine.insertVar name declType sx)) s1
                    )
                    { sTop | localCanTypes = Dict.insert name defCanType sTop.localCanTypes }
            of
                ( ( monoBody0, entry ), s3 ) ->
                    -- Takes part in handing nested let-functions' use-site overlays up (see `flushLocalMultiEnrich`).
                    case flushLocalMultiEnrich name entry [] monoBody0 s3 of
                        ( monoBody, s4 ) ->
                            case multiInstances entry of
                                Just instances ->
                                    translateTailDefInstances name typedArgs tailBody defCanType instances monoBody letCanType s4

                                Nothing ->
                                    translateTailDefSingle name typedArgs tailBody defCanType entry monoBody letCanType s4


{-| Returns the functions of a recursive group whose outermost `Let` is that of `def`, and the
expression that the group's `Let`s are around.

The result is `Nothing` for a `Let` that is `Alone`. It is also `Nothing` when no member's type has a
type variable of its own: each function then has one type, and `translateLetAlone` will do.

-}
groupOf : TOpt.Grouping -> TOpt.Def TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId -> Engine.S -> Maybe ( List ( Name, TOpt.Expr TypeIds.MVarId ), TOpt.Expr TypeIds.MVarId )
groupOf grouping0 def0 body0 s =
    let
        ownVariable ( _, rhs ) =
            List.any (\v -> not (Dict.member (Engine.mvarIdKey v) s.itemAux.enclosing)) (TypeSubst.collectMVarIds (TOpt.typeOf rhs) [])

        go grouping def body members =
            case ( grouping, def, body ) of
                ( TOpt.WithNext, TOpt.Def _ name rhs _, TOpt.Let next def1 body1 _ ) ->
                    go next def1 body1 (( name, rhs ) :: members)

                ( TOpt.Alone, TOpt.Def _ name rhs _, _ ) ->
                    ( List.reverse (( name, rhs ) :: members), body )

                _ ->
                    -- A `TailDef` is never of a group (`LocalOpt.Typed.Expression`).
                    ( [], body )
    in
    case go grouping0 def0 body0 [] of
        ( (_ :: _ :: _) as members, body ) ->
            if List.any ownVariable members then
                Just ( members, body )

            else
                Nothing

        _ ->
            Nothing


{-| Translates a group of local functions that call one another, with one copy of a function for each
type it is used at in `body` or in a copy of a member.

The body is translated first, then a copy for each recorded type, which can record further types,
until none is new. While a member is translated its own entry is off the stack, so that a use of
itself keeps its name, as in `buildLocalDefs`.

-}
translateGroup : List ( Name, TOpt.Expr TypeIds.MVarId ) -> TOpt.Expr TypeIds.MVarId -> Can.Type TypeIds.MVarId -> Step Mono.MonoExpr
translateGroup members body letCanType s0 =
    let
        entryOf ( name, rhs ) =
            { defName = name
            , instances = Mono.specMapEmpty
            , rhsLam = rhsLamOf rhs
            , rhsPap = Nothing
            , homeTag = s0.itemAux.currentLocalInstance
            , grouped = True
            , pendingEnrich = Dict.empty
            }

        count =
            List.length members

        withNames sx =
            List.foldl
                (\( name, rhs ) st ->
                    case classifyAs Mono.tkClassLet (TOpt.typeOf rhs) st of
                        ( t, st1 ) ->
                            Engine.insertVar name t st1
                )
                sx
                members

        sA =
            { s0
                | localCanTypes = List.foldl (\( name, rhs ) acc -> Dict.insert name (TOpt.typeOf rhs) acc) s0.localCanTypes members
                , localMulti = List.map entryOf members ++ s0.localMulti
            }

        instancesOf name st =
            List.take count st.localMulti
                |> List.filter (\e -> e.defName == name)
                |> List.concatMap (\e -> Mono.specMapValues e.instances)

        copy ( name, rhs ) inst st =
            let
                own =
                    List.filter (\e -> e.defName == name) (List.take count st.localMulti)

                others =
                    List.filter (\e -> e.defName /= name) (List.take count st.localMulti)

                outer =
                    List.drop count st.localMulti

                back st1 =
                    { st1 | localMulti = own ++ st1.localMulti }

                off =
                    { st | localMulti = others ++ outer }
            in
            case retranslateAtInstance name inst.ordinal rhs inst.monoType off of
                ( e, st1 ) ->
                    ( Mono.MonoDef inst.freshName (MonoTraverse.renameLocal name inst.freshName e), back st1 )

        allInstances st =
            List.concatMap (\member -> List.map (Tuple.pair member) (instancesOf (Tuple.first member) st)) members

        go built defs st =
            case List.filter (\( _, inst ) -> not (Dict.member inst.freshName built)) (allInstances st) of
                [] ->
                    ( defs, st )

                ( member, inst ) :: _ ->
                    case
                        if Dict.size built == copiesBeforeAsking then
                            PolymorphicRecursion.growingCycle (uses st)

                        else
                            Nothing
                    of
                        Just cycle ->
                            ( defs, noteLocalGrowth cycle st )

                        Nothing ->
                            case copy member inst st of
                                ( d, st1 ) ->
                                    go (Dict.insert inst.freshName () built) (d :: defs) st1

        -- The uses that the members make of each other, for `PolymorphicRecursion`,
        -- starting from those that have a copy to make. The state of these translations is dropped.
        uses st =
            let
                opened =
                    List.map (\( name, rhs ) -> ( ( name, rhs ), openLocal name (TOpt.typeOf rhs) st )) members

                without =
                    { st
                        | localMulti =
                            List.map (\e -> { e | instances = Mono.specMapEmpty }) (List.take count st.localMulti)
                                ++ List.drop count st.localMulti
                    }

                -- The uses that one member makes, each with the member used.
                usesOf member own =
                    case copy member { freshName = own.name, monoType = own.tipe, ordinal = 0 } without of
                        ( _, st1 ) ->
                            List.concatMap
                                (\( _, used ) -> List.map (Tuple.pair used) (instancesOf used.name st1))
                                opened

                walk seen pending acc =
                    case List.filter (\( _, own ) -> List.member own.name pending && not (List.member own.name seen)) opened of
                        [] ->
                            acc

                        ( member, own ) :: _ ->
                            let
                                made =
                                    usesOf member own
                            in
                            walk (own.name :: seen)
                                (List.map (\( used, _ ) -> used.name) made ++ pending)
                                (List.concatMap (\( used, inst ) -> PolymorphicRecursion.uses used inst.monoType) made ++ acc)
            in
            walk [] (List.map (\( ( name, _ ), _ ) -> name) (allInstances st)) []
    in
    case Engine.scoped (\sx -> translate body (withNames sx)) sA of
        ( monoBody, s1 ) ->
            case go Dict.empty [] s1 of
                ( defs, s2 ) ->
                    let
                        entries =
                            List.take count s2.localMulti

                        entry =
                            { defName = String.join "+" (List.map Tuple.first members)
                            , instances = Mono.specMapEmpty
                            , rhsLam = Nothing
                            , rhsPap = Nothing
                            , homeTag = s0.itemAux.currentLocalInstance
                            , grouped = True
                            , pendingEnrich = List.foldl (\e acc -> Dict.union e.pendingEnrich acc) Dict.empty entries
                            }

                        wrapped =
                            List.foldl (\d acc -> Mono.MonoLet d acc (Mono.typeOf acc)) monoBody (List.reverse (inOrderOfUse (List.reverse defs)))
                    in
                    case flushLocalMultiEnrich entry.defName entry [] wrapped { s2 | localMulti = List.drop count s2.localMulti } of
                        ( expr, s3 ) ->
                            case classifyAs Mono.tkClassLet letCanType s3 of
                                ( letType0, s4 ) ->
                                    ( retypeLet
                                        (if
                                            Mono.containsAnyMVar letType0
                                                || (not (monoTypeMentionsEco (Mono.typeOf monoBody)) && numericLeafOnlyDiff letType0 (Mono.typeOf monoBody))
                                         then
                                            Mono.typeOf monoBody

                                         else
                                            letType0
                                        )
                                        expr
                                    , s4
                                    )


{-| How many copies of a group of local functions are made before `translateGroup` finds out whether they
end. The number is only the occasion to ask: the answer does not depend on it.
-}
copiesBeforeAsking : Int
copiesBeforeAsking =
    8


{-| Returns the type of a local function with stand-ins for its own type variables
(`PolymorphicRecursion.open`). Those of the definitions around it have one type in this item.
-}
openLocal : Name -> Can.Type TypeIds.MVarId -> Engine.S -> PolymorphicRecursion.Opened
openLocal name canType s =
    let
        known =
            List.foldl
                (\var acc ->
                    if Dict.member (Engine.mvarIdKey var) s.itemAux.enclosing then
                        Dict.insert (Id.toComparable var) (Tuple.first (classifyAs Mono.tkClassMisc (Can.TVar var) s)) acc

                    else
                        acc
                )
                Dict.empty
                (TypeSubst.collectMVarIds canType [])
    in
    PolymorphicRecursion.open (\var -> Engine.classOf var s.env == Just Vars.Number) known name canType


{-| Records that local functions of the current item call each other at ever larger types, which ends
the loop.
-}
noteLocalGrowth : PolymorphicRecursion.Cycle -> Engine.S -> Engine.S
noteLocalGrowth cycle s =
    let
        growth =
            s.growth

        text =
            PolymorphicRecursion.message
                (s.itemAux.currentSpecId
                    |> Maybe.andThen (\specId -> Registry.lookupSpecKey specId s.registry)
                    |> Maybe.map (\( global, _ ) -> Registry.prettyGlobal global)
                )
                cycle
    in
    Engine.notePendingFailure (Engine.LimitExceeded text) { s | growth = { growth | local = text :: growth.local } }


{-| Orders the copies of a group so that each one comes after the ones it mentions, with those that
mention each other next to one another. `Compiler.MonoOpt.LetGroup` finds the closures to build
together only in that order.
-}
inOrderOfUse : List Mono.MonoDef -> List Mono.MonoDef
inOrderOfUse defs =
    let
        nameOf def =
            case def of
                Mono.MonoDef n _ ->
                    n

                Mono.MonoTailDef n _ _ ->
                    n

        rhsOf def =
            case def of
                Mono.MonoDef _ e ->
                    e

                Mono.MonoTailDef _ _ e ->
                    e

        names =
            Set.fromList (List.map nameOf defs)

        mentioned def =
            MonoTraverse.foldExpr
                (\e acc ->
                    case e of
                        Mono.MonoVarLocal n _ ->
                            if Set.member n names then
                                Set.insert n acc

                            else
                                acc

                        _ ->
                            acc
                )
                Set.empty
                (rhsOf def)
    in
    Graph.stronglyConnComp (List.map (\d -> ( d, nameOf d, Set.toList (mentioned d) )) defs)
        |> List.concatMap
            (\scc ->
                case scc of
                    Graph.AcyclicSCC d ->
                        [ d ]

                    Graph.CyclicSCC d ds ->
                        d :: ds
            )


{-| Builds the `let` of a value that has been translated once.

The name is bound at the value's classified type, or at the right-hand side's own
type where the classified type has a type variable, is a narrower record, or
differs only as `numericLeafOnlyDiff` allows (for types without a `CEcoValue`
variable). With LSS on, a classified type that is kept is given the right-hand
side's lambda sets.

-}
translateValueLet : Name -> Can.Type TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId -> Can.Type TypeIds.MVarId -> ( Mono.MonoExpr, Engine.S ) -> ( Mono.MonoExpr, Engine.S )
translateValueLet name defCanType body letCanType ( monoDefBody, s2 ) =
    case classifyAs Mono.tkClassLet defCanType s2 of
        ( defMonoType0, s3 ) ->
            let
                bodyType =
                    Mono.typeOf monoDefBody

                useBodyType =
                    Mono.containsAnyMVar defMonoType0
                        || recordKeySubset defMonoType0 bodyType
                        || (not (monoTypeMentionsEco bodyType) && numericLeafOnlyDiff defMonoType0 bodyType)

                letOverlay =
                    s3.env.lss.enabled

                defType =
                    if useBodyType then
                        bodyType

                    else if letOverlay then
                        Mono.overlayAnnotations defMonoType0 bodyType

                    else
                        defMonoType0

                -- Counts a binding whose right-hand side's lambda sets are dropped.
                s3b =
                    if not s3.env.lss.report || useBodyType || letOverlay || not (canTypeHasArrow defCanType) then
                        s3

                    else
                        Engine.bumpArgFlowCensus "leak|letAnno" s3
            in
            Engine.scoped
                (\sx -> finishLet (Mono.MonoDef name monoDefBody) body letCanType (Engine.insertVar name defType sx))
                s3b


{-| Tells whether a `let`-bound value of type `defCanType` can turn out to have an open
type: its classified type has a type variable before the value is translated, which can
only decide more of it.
-}
mayBeOpen : Can.Type TypeIds.MVarId -> Engine.S -> Bool
mayBeOpen defCanType s =
    KernelAbiFacts.hasAnyFreeVar defCanType && isOpenAt defCanType s


{-| Tells whether the classified type of `canType` has a type variable now.
-}
isOpenAt : Can.Type TypeIds.MVarId -> Engine.S -> Bool
isOpenAt canType s =
    Mono.containsAnyMVar (Tuple.first (classifyAs Mono.tkClassLet canType s))


{-| A name that a destructuring `let` binds: what the right-hand side is bound to, or a name
that one of the destructors after it binds. `open` says that its type is known only from its
uses.
-}
type alias Bound =
    { name : Name
    , path : TOpt.Path
    , tipe : Can.Type TypeIds.MVarId
    , open : Bool
    }


{-| One copy of the right-hand side of a destructuring `let`: store variables for its type and for
the types of the bound names in it, the type each name is taken at, and the instances of the
names (bound name, name of the instance) that are read from this copy.
-}
type alias Copy =
    { slots : Dict.Dict Name Vars.Variable
    , taken : Dict.Dict Name Mono.MonoType
    , reads : List ( Name, Name )
    }


{-| Returns the names a destructuring `let` binds, in order, and the expression they are in
scope in. The first is the name of the right-hand side.
-}
boundBy : Name -> Can.Type TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId -> Engine.S -> ( List Bound, TOpt.Expr TypeIds.MVarId )
boundBy name defCanType body s =
    let
        bound n path tipe =
            { name = n, path = path, tipe = tipe, open = mayBeOpen tipe s }

        go acc expr =
            case expr of
                TOpt.Destruct (TOpt.Destructor n path meta) inner _ ->
                    if List.any (\b -> b.name == pathRootName path) acc then
                        go (bound n path meta.tipe :: acc) inner

                    else
                        ( List.reverse acc, expr )

                _ ->
                    ( List.reverse acc, expr )
    in
    go [ bound name (TOpt.Root name) defCanType ] body


{-| Tells whether a `let` takes its value apart and binds a name whose type only the uses of
the name say. A value made of numbers only is left to `translateNumberMultiLet`.
-}
opensNames : Name -> Can.Type TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId -> Engine.S -> Bool
opensNames name defCanType body s =
    case body of
        TOpt.Destruct (TOpt.Destructor _ path _) _ _ ->
            (pathRootName path == name)
                && List.any .open (List.drop 1 (Tuple.first (boundBy name defCanType body s)))
                && not (Tuple.first (isNumberMultiEligible defCanType s))

        _ ->
            False


{-| Translates a `let` that takes a value apart, as `let ( get, set ) = rhs in body`, where the
type of a name is known only from its uses.

The body is translated first, and each use of such a name records its type. The right-hand side is
then translated once for each combination of types that is needed: as long as the recorded types fit
one type of the right-hand side, as they do when each name is used at one type, there is one
copy.

-}
translateOpenDestructuring : Name -> TOpt.Expr TypeIds.MVarId -> Can.Type TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId -> Can.Type TypeIds.MVarId -> Step Mono.MonoExpr
translateOpenDestructuring name defBody defCanType letBody letCanType s0 =
    let
        ( members, body ) =
            boundBy name defCanType letBody s0
    in
    case translateUsesOf members body (connectTypes (TOpt.typeOf body) letCanType s0) of
        ( ( monoBody0, entries0 ), s1 ) ->
            let
                ( monoBody, entries ) =
                    Dict.foldl
                        (\n entry ( b, acc ) -> mergeInstances b entry |> Tuple.mapSecond (\e -> Dict.insert n e acc))
                        ( monoBody0, Dict.empty )
                        entries0
            in
            case Engine.foldlS (placeMember members entries monoBody) [] members s1 of
                ( placed, s2 ) ->
                    case
                        if List.isEmpty placed then
                            newCopy members s2 |> Tuple.mapFirst List.singleton

                        else
                            ( placed, s2 )
                    of
                        ( copies, s3 ) ->
                            case Engine.foldlS (buildCopy members entries defBody) ( [], Dict.empty ) (List.indexedMap Tuple.pair copies) s3 of
                                ( ( wrapsRev, types ), s4 ) ->
                                    case classifyAs Mono.tkClassLet letCanType s4 of
                                        ( letType0, s5 ) ->
                                            let
                                                withSets =
                                                    if s5.env.lss.enabled then
                                                        overlayLocalMultiUses Dict.empty types monoBody

                                                    else
                                                        monoBody

                                                letType =
                                                    if
                                                        Mono.containsAnyMVar letType0
                                                            || (not (monoTypeMentionsEco (Mono.typeOf monoBody)) && numericLeafOnlyDiff letType0 (Mono.typeOf monoBody))
                                                    then
                                                        Mono.typeOf monoBody

                                                    else
                                                        letType0
                                            in
                                            ( List.foldl (\wrap acc -> wrap acc) withSets wrapsRev |> retypeLet letType, s5 )


{-| Translates `body` with the uses of each open name recorded, and returns it with what was
recorded, by name.
-}
translateUsesOf : List Bound -> TOpt.Expr TypeIds.MVarId -> Step ( Mono.MonoExpr, Dict.Dict Name Engine.NumberMultiEntry )
translateUsesOf members body s0 =
    let
        bind member s =
            case classifyAs Mono.tkClassDestr member.tipe s of
                ( t, s1 ) ->
                    Engine.insertVar member.name t s1

        go rest s =
            case rest of
                [] ->
                    Tuple.mapFirst (\e -> ( e, Dict.empty )) (Engine.scoped (\sx -> translate body (List.foldl bind sx members)) s)

                member :: others ->
                    if member.open then
                        case Engine.withLocalMulti Nothing Nothing member.name (go others) (withBoundType member.name member.tipe s) of
                            ( ( ( e, entries ), entry ), s1 ) ->
                                case flushLocalMultiEnrich member.name entry [] e s1 of
                                    ( e1, s2 ) ->
                                        ( ( e1, Dict.insert member.name entry entries ), s2 )

                    else
                        go others s
    in
    go members s0


{-| Adds what is read from the bound name `member` to the copies: each instance of an open name,
or the name itself when its type is known, to the first copy that can have that type.
-}
placeMember : List Bound -> Dict.Dict Name Engine.NumberMultiEntry -> Mono.MonoExpr -> Bound -> List Copy -> Step (List Copy)
placeMember members entries monoBody member copies s0 =
    if member.open then
        case Dict.get member.name entries of
            Just entry ->
                case
                    Engine.foldlS (\inst acc -> placeRead members member.name inst.freshName inst.monoType acc)
                        copies
                        (List.sortBy .ordinal (Mono.specMapValues entry.instances))
                        s0
                of
                    ( placed, s1 ) ->
                        -- A `case` reads a name at its own type without a reference to it. The first
                        -- instance has the name itself, and then has that type too, since such a name
                        -- is not generalized.
                        if not (List.any (\i -> i.freshName == member.name) (Mono.specMapValues entry.instances)) && readAsRoot member.name monoBody then
                            case classifyAs Mono.tkClassDestr member.tipe s1 of
                                ( t, s2 ) ->
                                    placeRead members member.name member.name t placed s2

                        else
                            ( placed, s1 )

            Nothing ->
                ( copies, s0 )

    else if pathIsRoot member.path then
        ( copies, s0 )

    else
        case classifyAs Mono.tkClassDestr member.tipe s0 of
            ( t, s1 ) ->
                placeRead members member.name member.name t copies s1


{-| Tells whether a `case` or a destructor in `body` reads from the variable `name` itself.
-}
readAsRoot : Name -> Mono.MonoExpr -> Bool
readAsRoot name body =
    MonoTraverse.foldExpr
        (\e acc ->
            acc
                || (case e of
                        Mono.MonoCase _ root _ _ _ ->
                            root == name

                        Mono.MonoDestruct (Mono.MonoDestructor _ path _) _ _ ->
                            MonoTraverse.pathRoot path == name

                        Mono.MonoVarLocal n _ ->
                            n == name

                        _ ->
                            False
                   )
        )
        False
        body


{-| Tells whether a path is a variable itself and not a part of it.
-}
pathIsRoot : TOpt.Path -> Bool
pathIsRoot path =
    case path of
        TOpt.Root _ ->
            True

        _ ->
            False


{-| Adds the read of the bound name `name` at type `t`, whose name in the output is `instance`, to the
first of `copies` that can have that type, or to a new copy.
-}
placeRead : List Bound -> Name -> Name -> Mono.MonoType -> List Copy -> Step (List Copy)
placeRead members name instance t copies s0 =
    let
        read copy =
            { copy | reads = ( name, instance ) :: copy.reads, taken = Dict.insert name t copy.taken }
    in
    case copies of
        [] ->
            case newCopy members s0 of
                ( copy, s1 ) ->
                    ( [ read copy ], Tuple.second (takeAt name t copy s1) )

        copy :: rest ->
            case Dict.get name copy.taken of
                Just taken ->
                    if Mono.eqKeyLayout taken t then
                        ( read copy :: rest, s0 )

                    else
                        placeRead members name instance t rest s0 |> Tuple.mapFirst ((::) copy)

                Nothing ->
                    case takeAt name t copy s0 of
                        ( True, s1 ) ->
                            ( read copy :: rest, s1 )

                        ( False, s1 ) ->
                            placeRead members name instance t rest { s1 | store = s0.store } |> Tuple.mapFirst ((::) copy)


{-| Gives the slot of `name` in `copy` the type `t`, and tells whether it can have it.
-}
takeAt : Name -> Mono.MonoType -> Copy -> Step Bool
takeAt name t copy s0 =
    case Dict.get name copy.slots of
        Just slot ->
            case Store.monoTypeToVarS t s0 of
                ( var, s1 ) ->
                    Store.unifyStep slot var s1

        Nothing ->
            ( False, s0 )


{-| Returns a copy with type variables of its own (but see `knownIn`). The types of all bound names are instantiated
together, since one variable can be in several of them.
-}
newCopy : List Bound -> Step Copy
newCopy members s0 =
    let
        joint =
            List.foldr (\m acc -> Can.TTuple m.tipe acc Nothing) Can.TUnit members

        slotsOf rest var acc s =
            case rest of
                [] ->
                    ( acc, s )

                m :: others ->
                    case Engine.liftIO (UF.get var) s of
                        ( desc, s1 ) ->
                            case desc.content of
                                Vars.Structure (Vars.Tuple1 a b _) ->
                                    slotsOf others b (Dict.insert m.name a acc) s1

                                _ ->
                                    ( acc, s1 )
    in
    case knownIn (TypeSubst.collectMVarIds joint []) s0 of
        ( known, sK ) ->
            case Store.loadTypeOfUse known joint sK of
                ( var, s1 ) ->
                    case slotsOf members var Dict.empty s1 of
                        ( slots, s2 ) ->
                            ( { slots = slots, taken = Dict.empty, reads = [] }, s2 )


{-| Returns those of the type variables whose type the item's store knows. They belong to an enclosing
definition, so all copies share them.
-}
knownIn : List TypeIds.MVarId -> Step (List TypeIds.MVarId)
knownIn ids s0 =
    List.foldl
        (\id ( acc, s ) ->
            case classifyAs Mono.tkClassMisc (Can.TVar id) s of
                ( t, s1 ) ->
                    ( if Mono.containsAnyMVar t then
                        acc

                      else
                        id :: acc
                    , s1
                    )
        )
        ( [], s0 )
        ids


{-| Translates the right-hand side for one copy, and returns functions that put its definition and
the destructors that read from it around an expression, and the types of the instances.
-}
buildCopy : List Bound -> Dict.Dict Name Engine.NumberMultiEntry -> TOpt.Expr TypeIds.MVarId -> ( Int, Copy ) -> ( List (Mono.MonoExpr -> Mono.MonoExpr), Dict.Dict Name Mono.MonoType ) -> Step ( List (Mono.MonoExpr -> Mono.MonoExpr), Dict.Dict Name Mono.MonoType )
buildCopy members entries defBody ( index, copy ) ( wraps0, types0 ) s0 =
    let
        -- The name that the other destructors of this copy read a bound name from.
        rootOf member =
            if index == 0 && not (Dict.member member.name entries) then
                member.name

            else
                member.name ++ "$r" ++ String.fromInt index

        roots =
            Dict.fromList (List.map (\m -> ( m.name, rootOf m )) members)

        readsOf member =
            List.filter (\( n, _ ) -> n == member.name) (List.reverse copy.reads) |> List.map Tuple.second

        -- Bound names that are read, or that one that is needed is read from.
        needed =
            List.foldr
                (\m acc ->
                    if Dict.member m.name acc || not (List.isEmpty (readsOf m)) then
                        Dict.insert (pathRootName m.path) () (Dict.insert m.name () acc)

                    else
                        acc
                )
                Dict.empty
                members

        asRoot member =
            List.any (\m -> not (pathIsRoot m.path) && pathRootName m.path == member.name && Dict.member m.name needed) members

        destruct member ( wraps, types ) s =
            let
                path =
                    replacePathRoot (Maybe.withDefault member.name (Dict.get (pathRootName member.path) roots)) member.path

                names =
                    EverySet.toList
                        (EverySet.fromList identity
                            (readsOf member
                                ++ (if asRoot member then
                                        [ rootOf member ]

                                    else
                                        []
                                   )
                            )
                        )
            in
            if List.isEmpty names then
                ( ( wraps, types ), s )

            else
                case specializePath path s of
                    ( monoPath, s1 ) ->
                        let
                            t =
                                Mono.getMonoPathType monoPath
                        in
                        ( ( List.foldl (\n acc -> (\e -> Mono.MonoDestruct (Mono.MonoDestructor n monoPath t) e (Mono.typeOf e)) :: acc) wraps names
                          , List.foldl (\n acc -> Dict.insert n t acc) types names
                          )
                        , List.foldl (\n sx -> Engine.insertVar n t sx) s1 names
                        )
    in
    case ( members, List.head members |> Maybe.andThen (\m -> Dict.get m.name copy.slots) ) of
        ( root :: others, Just rootVar ) ->
            case Store.zonkToMono rootVar s0 of
                ( rootType, s1 ) ->
                    case retranslateAtInstance root.name index defBody rootType s1 of
                        ( value, s2 ) ->
                            let
                                t =
                                    Mono.typeOf value

                                define n e =
                                    \inner -> Mono.MonoLet (Mono.MonoDef n e) inner (Mono.typeOf inner)

                                rootWraps =
                                    List.foldl (\n acc -> define n (Mono.MonoVarLocal (rootOf root) t) :: acc)
                                        (define (rootOf root) value :: wraps0)
                                        (readsOf root)

                                rootTypes =
                                    List.foldl (\n acc -> Dict.insert n t acc) types0 (readsOf root)
                            in
                            Engine.scoped
                                (\sx -> Engine.foldlS destruct ( rootWraps, rootTypes ) others (Engine.insertVar (rootOf root) t sx))
                                s2

        _ ->
            ( ( wraps0, types0 ), s0 )


{-| Returns the name of a `let` in `ItemAux.openLets`: the bound name and where the
definition starts.
-}
letKey : A.Region -> Name -> String
letKey (A.Region (A.Position row col) _) name =
    name ++ "@" ++ String.fromInt row ++ ":" ++ String.fromInt col


{-| Translates a `let` that binds a value whose type its definition may leave open
(`mayBeOpen`), as in `let r = { a = Nothing } in f r`. Only the uses say what the type
variable is, as for a function, so the value is translated once per type it is used at.
With a variable left in it, the value and its uses could have different forms
(`Compiler.Monomorphize.RepresentationMeets`).

The value is first translated as a trial, to see whether its type is open. If it is, the
`let` body is translated with the uses recorded, and each recorded type gets a definition
(`finishLocalMultiLet`). A value used at two types is thus computed twice. If a use has a
type that the open type cannot become (`closes`), such as a record with fewer fields, the
value is translated once, as if its type were not open.

Every translation that is not used is dropped with the state it left. If a trial also tried
the open `let`s inside it, each level of nesting would double the work. So a trial does not
look at their uses, and a `let` that was given up once is not tried again in this item
(`Engine.OpenLets`). An expression is then translated one more time for each open `let`
whose value it is in.

-}
translateOpenLet : String -> Name -> TOpt.Expr TypeIds.MVarId -> Can.Type TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId -> Can.Type TypeIds.MVarId -> Step Mono.MonoExpr
translateOpenLet key name defBody defCanType body letCanType s0 =
    let
        openLets =
            s0.itemAux.openLets

        once s =
            translate defBody s |> translateValueLet name defCanType body letCanType
    in
    if openLets.inTrial then
        once (setOpenLets { openLets | skipped = True } s0)

    else if Dict.member key openLets.givenUp then
        once s0

    else
        let
            ( trial, sTrial ) =
                translate defBody (setOpenLets { openLets | inTrial = True, skipped = False } s0)

            openType =
                Mono.typeOf trial
        in
        if not (Mono.containsAnyMVar openType && isOpenAt defCanType sTrial) then
            if sTrial.itemAux.openLets.skipped then
                once s0

            else
                translateValueLet name defCanType body letCanType ( trial, setOpenLets openLets sTrial )

        else
            case translateLetUses name defBody body s0 of
                ( ( monoBody, entry ), s1 ) ->
                    if List.all (\inst -> closes openType inst.monoType) (Mono.specMapValues entry.instances) then
                        finishLocalMultiLet name defBody letCanType ( ( monoBody, entry ), s1 )

                    else
                        once (setOpenLets { openLets | givenUp = Dict.insert key () s1.itemAux.openLets.givenUp } s0)


{-| Returns the state with `ItemAux.openLets` replaced.
-}
setOpenLets : Engine.OpenLets -> Engine.S -> Engine.S
setOpenLets openLets s =
    let
        aux =
            s.itemAux
    in
    { s | itemAux = { aux | openLets = openLets } }


{-| Tells whether `b` is `a` with types in place of its type variables, apart from
lambda sets.
-}
closes : Mono.MonoType -> Mono.MonoType -> Bool
closes a b =
    let
        all xs ys =
            List.length xs == List.length ys && List.all identity (List.map2 (\x y -> closes (Hash.value x) (Hash.value y)) xs ys)
    in
    case ( a, b ) of
        ( Mono.MVar _ _, _ ) ->
            True

        ( Mono.MList x, Mono.MList y ) ->
            closes (Hash.value x) (Hash.value y)

        ( Mono.MTuple xs, Mono.MTuple ys ) ->
            all (Mono.tupleToList xs) (Mono.tupleToList ys)

        ( Mono.MRecord xs, Mono.MRecord ys ) ->
            Dict.keys xs == Dict.keys ys && all (Dict.values xs) (Dict.values ys)

        ( Mono.MCustom home1 name1 xs, Mono.MCustom home2 name2 ys ) ->
            home1 == home2 && name1 == name2 && all xs ys

        ( Mono.MFunction _ params1 result1, Mono.MFunction _ params2 result2 ) ->
            all (result1 :: params1) (result2 :: params2)

        _ ->
            Mono.eqKeyLayout a b


{-| Returns the recorded instances of a let-bound function when there are two
or more, else `Nothing`.
-}
multiInstances : Engine.NumberMultiEntry -> Maybe (List Engine.NumberInstance)
multiInstances entry =
    case Mono.specMapValues entry.instances of
        (_ :: _ :: _) as instances ->
            Just instances

        _ ->
            Nothing


{-| Translates a local tail-recursive function used at one type or none, once,
under its own name, and builds the `let` around the already translated body.

With one recorded instance, the definition's type is unified, best effort, with
that instance's type in the item store, and the parameter and definition types
come from it (`tailDefBindingTypes`); with none, they are classified. The
`let`'s type is the body's type where the classified one has a type variable, or
where the body's has no `CEcoValue` variable and `numericLeafOnlyDiff` holds.

-}
translateTailDefSingle : Name -> List ( A.Located Name, Can.Type TypeIds.MVarId ) -> TOpt.Expr TypeIds.MVarId -> Can.Type TypeIds.MVarId -> Engine.NumberMultiEntry -> Mono.MonoExpr -> Can.Type TypeIds.MVarId -> Step Mono.MonoExpr
translateTailDefSingle name typedArgs tailBody defCanType entry monoBody letCanType s4 =
    let
        singleInstance =
            case Mono.specMapValues entry.instances of
                [ inst ] ->
                    Just inst.monoType

                _ ->
                    Nothing

        ( maybeAnnVar, s5 ) =
            case singleInstance of
                Just instType ->
                    case Store.loadTypeS defCanType (encloses defCanType s4) of
                        ( annVar, sL1 ) ->
                            case Store.monoTypeToVarS instType sL1 of
                                ( demandVar, sL2 ) ->
                                    ( Just annVar, unifyStepBestEffort annVar demandVar sL2 )

                Nothing ->
                    ( Nothing, s4 )
    in
    case tailDefBindingTypes maybeAnnVar typedArgs defCanType (poisonTailCallChangedMaybe name typedArgs tailBody maybeAnnVar s5) of
        ( ( monoParams, defType ), s6 ) ->
            case
                withLoopFrame typedArgs
                    (Engine.scoped
                        (\sx -> translate tailBody (insertVars monoParams (Engine.insertVar name defType sx)))
                    )
                    s6
            of
                ( monoTailBody, s7 ) ->
                    case classifyAs Mono.tkClassLet letCanType s7 of
                        ( letType0, s8 ) ->
                            let
                                letType =
                                    if
                                        Mono.containsAnyMVar letType0
                                            || (not (monoTypeMentionsEco (Mono.typeOf monoBody)) && numericLeafOnlyDiff letType0 (Mono.typeOf monoBody))
                                    then
                                        Mono.typeOf monoBody

                                    else
                                        letType0
                            in
                            ( Mono.MonoLet (Mono.MonoTailDef name monoParams monoTailBody) monoBody letType, s8 )


{-| Translates a local tail-recursive function used at two or more types,
once per type, and nests the `let`s around the already translated body.

The body's uses already name the instances' bindings (`f`, `f$1`, ...). Each
instance's definition is translated at its type in a scratch store
(`retranslateTailAtInstance`), and its references to itself, tail calls
included, are renamed to the instance's name (`MonoTraverse.renameLocal`).

-}
translateTailDefInstances : Name -> List ( A.Located Name, Can.Type TypeIds.MVarId ) -> TOpt.Expr TypeIds.MVarId -> Can.Type TypeIds.MVarId -> List Engine.NumberInstance -> Mono.MonoExpr -> Can.Type TypeIds.MVarId -> Step Mono.MonoExpr
translateTailDefInstances name typedArgs tailBody defCanType instances monoBody letCanType s0 =
    case
        Engine.traverse
            (\( ord, inst ) sx ->
                case retranslateTailAtInstance name ord typedArgs tailBody defCanType inst.monoType sx of
                    ( ( monoParams, monoTailBody ), sx1 ) ->
                        ( Mono.MonoTailDef inst.freshName monoParams (MonoTraverse.renameLocal name inst.freshName monoTailBody), sx1 )
            )
            (List.indexedMap Tuple.pair instances)
            s0
    of
        ( instanceDefs, s1 ) ->
            case classifyAs Mono.tkClassLet letCanType s1 of
                ( letType0, s2 ) ->
                    let
                        letType =
                            if
                                Mono.containsAnyMVar letType0
                                    || (not (monoTypeMentionsEco (Mono.typeOf monoBody)) && numericLeafOnlyDiff letType0 (Mono.typeOf monoBody))
                            then
                                Mono.typeOf monoBody

                            else
                                letType0
                    in
                    ( List.foldl (\d acc -> Mono.MonoLet d acc (Mono.typeOf acc)) monoBody (List.reverse instanceDefs)
                        |> retypeLet letType
                    , s2
                    )


{-| Translates one instance of a local tail-recursive function, returning its
parameters and body.

The work happens in a scratch store, under the instance's own tag; the item's
store, memos and store-scoped state are put back afterwards. The definition's
type is unified, best effort, with the instance's type, the parameter and
definition types are taken from it (`tailDefBindingTypes`), and the body is
translated under the function's bare name.

-}
retranslateTailAtInstance : Name -> Int -> List ( A.Located Name, Can.Type TypeIds.MVarId ) -> TOpt.Expr TypeIds.MVarId -> Can.Type TypeIds.MVarId -> Mono.MonoType -> Step ( List ( Name, Mono.MonoType ), Mono.MonoExpr )
retranslateTailAtInstance name ord typedArgs tailBody defCanType instType s0 =
    case Engine.localInstanceTagFor ord s0 of
        ( instTag, sOuter ) ->
            let
                ( known, sT ) =
                    knownVariables sOuter

                clearedA =
                    Engine.clearedAux sT.itemAux

                sFresh =
                    { sT | store = Engine.freshStore, memo = Dict.empty, revMemo = Array.empty, itemAux = { clearedA | currentLocalInstance = instTag, retranslating = Nothing } }

                step sx0 =
                    case Store.loadTypeS defCanType sx0 of
                        ( annVar, sx1 ) ->
                            case Store.monoTypeToVarS instType sx1 of
                                ( demandVar, sx2 ) ->
                                    case tailDefBindingTypes (Just annVar) typedArgs defCanType (poisonTailCallChangedParams name typedArgs tailBody annVar (seedVariables known (unifyStepBestEffort annVar demandVar (encloses defCanType sx2)))) of
                                        ( ( monoParams, defType ), sx3 ) ->
                                            case
                                                withLoopFrame typedArgs
                                                    (Engine.scoped
                                                        (\sy -> translate tailBody (insertVars monoParams (Engine.insertVar name defType sy)))
                                                    )
                                                    sx3
                                            of
                                                ( monoTailBody, sx4 ) ->
                                                    ( ( monoParams, monoTailBody ), sx4 )
            in
            case step sFresh of
                ( result, s1 ) ->
                    ( result, { s1 | store = sT.store, memo = sT.memo, revMemo = sT.revMemo, itemAux = Engine.restoredAux sT.itemAux s1.itemAux } )


{-| Returns a local tail-recursive function's parameter types and its own
type.

Each parameter is classified as a parameter and the function's type as a `let`.
With LSS on and a seeded annotation variable, the function's type is given the
lambda sets of that variable read back and then widened
(`Engine.widenConsumed`), since a use of the function may be translated later.
Each parameter is given the sets of the matching parameter peeled from it when
the counts agree.

-}
tailDefBindingTypes : Maybe Vars.Variable -> List ( A.Located Name, Can.Type TypeIds.MVarId ) -> Can.Type TypeIds.MVarId -> Step ( List ( Name, Mono.MonoType ), Mono.MonoType )
tailDefBindingTypes maybeAnnVar typedArgs defCanType s0 =
    case
        Engine.traverse
            (\( locName, argType ) sx ->
                case classifyAs Mono.tkClassParam argType sx of
                    ( mt, sx1 ) ->
                        ( ( A.toValue locName, mt ), sx1 )
            )
            typedArgs
            s0
    of
        ( classifiedParams, s1 ) ->
            case classifyAs Mono.tkClassLet defCanType s1 of
                ( classifiedType, s2 ) ->
                    case ( s2.env.lss.enabled, maybeAnnVar ) of
                        ( True, Just annVar ) ->
                            case Store.zonkToMono annVar s2 of
                                ( zonkedType, s3 ) ->
                                    let
                                        funcType =
                                            -- A use of the function may be translated after it.
                                            Engine.widenConsumed True (Mono.overlayAnnotations classifiedType zonkedType)

                                        peeled =
                                            extractFieldTypes (List.length typedArgs) funcType

                                        monoParams =
                                            if List.length peeled == List.length classifiedParams then
                                                List.map2 (\( nm, mt ) pt -> ( nm, Mono.overlayAnnotations mt pt )) classifiedParams peeled

                                            else
                                                classifiedParams
                                    in
                                    ( ( monoParams, funcType ), Engine.bumpArgFlowCensus "letOverlay|tailFn" s3 )

                        _ ->
                            ( ( classifiedParams, classifiedType ), s2 )


{-| Translates a `let` body and builds the `let` around `monoDef`. The
`let`'s type is the body's type where the classified one has a type variable, or
where the body's has no `CEcoValue` variable and `numericLeafOnlyDiff` holds.
-}
finishLet : Mono.MonoDef -> TOpt.Expr TypeIds.MVarId -> Can.Type TypeIds.MVarId -> Step Mono.MonoExpr
finishLet monoDef body letCanType s0 =
    case translate body s0 of
        ( monoBody, s1 ) ->
            case classifyAs Mono.tkClassLet letCanType s1 of
                ( letType0, s2 ) ->
                    let
                        letType =
                            if
                                Mono.containsAnyMVar letType0
                                    || (not (monoTypeMentionsEco (Mono.typeOf monoBody)) && numericLeafOnlyDiff letType0 (Mono.typeOf monoBody))
                            then
                                Mono.typeOf monoBody

                            else
                                letType0
                    in
                    ( Mono.MonoLet monoDef monoBody letType, s2 )


{-| Binds each name to its type in the variable environment.
-}
insertVars : List ( Name, Mono.MonoType ) -> Engine.S -> Engine.S
insertVars pairs s0 =
    List.foldl (\( name, t ) sAcc -> Engine.insertVar name t sAcc) s0 pairs



-- ====== LET-BOUND NUMBERS ======


{-| Translates a `let` that binds a value of unresolved `number` type, once
per type it is used at.

The right-hand side is translated first at the type it has now (the eager
instance), and recorded as the first instance, which keeps the bare name. The
`let` body is then translated, each use recording the type it needs. A use as a
call's argument takes that type from the call, through a fresh copy of the
binding's type (`StashNumberMulti`), because every use carries the binding's own
type variables. Each other recorded type gets a copy named `n$v<k>`, translated
again at that type (`buildFloatDefs`). The eager definition is outermost and the
copies are nested inside it.

The eager definition is left out when there is a copy and the `let` body does not
use the bare name. The value is then computed once for each type it is needed at,
which shows when computing it has an effect, such as `Debug.log`.

-}
translateNumberMultiLet : Name -> TOpt.Expr TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId -> Can.Type TypeIds.MVarId -> Step Mono.MonoExpr
translateNumberMultiLet name defBody body letCanType sOuter =
    let
        s0 =
            withBoundType name (TOpt.typeOf defBody) sOuter
    in
    case translate defBody s0 of
        ( eagerBody, s1 ) ->
            case
                Engine.withNumberMulti name
                    (\sp ->
                        case Engine.recordNumberInstance name (Mono.typeOf eagerBody) sp of
                            ( _, s2 ) ->
                                -- Bound for readers other than a variable use, such as a destructor's root.
                                Engine.scoped (\sx -> translate body (Engine.insertVar name (Mono.typeOf eagerBody) sx)) s2
                    )
                    s1
            of
                ( ( monoBody, entry ), s4 ) ->
                    case buildFloatDefs name defBody entry s4 of
                        ( floatDefs, s5 ) ->
                            case classifyAs Mono.tkClassLet letCanType s5 of
                                ( letType0, s6 ) ->
                                    let
                                        letType =
                                            if
                                                Mono.containsAnyMVar letType0
                                                    || (not (monoTypeMentionsEco (Mono.typeOf monoBody)) && numericLeafOnlyDiff letType0 (Mono.typeOf monoBody))
                                            then
                                                Mono.typeOf monoBody

                                            else
                                                letType0

                                        eagerDef =
                                            Mono.MonoDef name eagerBody

                                        ( outerDef, innerDefs ) =
                                            case floatDefs of
                                                [] ->
                                                    ( eagerDef, [] )

                                                first :: rest ->
                                                    if exprReferencesLocal name monoBody then
                                                        ( eagerDef, floatDefs )

                                                    else
                                                        ( first, rest )

                                        bodyWithInner =
                                            List.foldl (\d acc -> Mono.MonoLet d acc (Mono.typeOf acc)) monoBody (List.reverse innerDefs)
                                    in
                                    ( Mono.MonoLet outerDef bodyWithInner letType, s6 )


{-| Returns a definition for each recorded instance of a let-bound number
other than the one that keeps the bare name, each translated again at its
instance's type (`retranslateAt`), so that `10 + 20` becomes a `Float`
addition in a `Float` copy.
-}
buildFloatDefs : Name -> TOpt.Expr TypeIds.MVarId -> Engine.NumberMultiEntry -> Step (List Mono.MonoDef)
buildFloatDefs name defBody entry s0 =
    Engine.traverse
        (\inst sx ->
            case retranslateAt defBody inst.monoType sx of
                ( e, sx1 ) ->
                    ( Mono.MonoDef inst.freshName e, sx1 )
        )
        (Mono.specMapValues entry.instances |> List.filter (\inst -> inst.freshName /= name))
        s0


{-| Translates an expression again at `instType`, as `retranslateWithTag`
does, keeping the enclosing instance tag. Copies of a let-bound number are not
given tags of their own: copies at different types already differ in layout.
-}
retranslateAt : TOpt.Expr TypeIds.MVarId -> Mono.MonoType -> Step Mono.MonoExpr
retranslateAt defBody instType s0 =
    retranslateWithTag s0.itemAux.currentLocalInstance s0.itemAux.retranslating defBody instType s0


{-| Translates instance `ord` of the let-bound function `name` at `instType`, as
`retranslateWithTag` does, under the instance's own tag
(`Engine.localInstanceTagFor`), so lambdas minted inside it can get member ids
apart from the same lambdas in other instances. When the right-hand side is a
lambda, a reference to `name` inside it is given this instance's member
(`injectRetranslatingSelf`).
-}
retranslateAtInstance : Name -> Int -> TOpt.Expr TypeIds.MVarId -> Mono.MonoType -> Step Mono.MonoExpr
retranslateAtInstance name ord defBody instType s0 =
    case Engine.localInstanceTagFor ord s0 of
        ( instTag, s1 ) ->
            retranslateWithTag instTag (Maybe.map (\( lam, arity ) -> ( name, lam, arity )) (rhsLamOf defBody)) defBody instType s1


{-| Translates `defBody` at `instType` in a scratch store, with the given
instance tag and self-reference record, and puts the item's store, memos and
store-scoped state back afterwards. The variable environment and the engine's
global state are kept, so the expression can refer to outer locals and
enqueue specs.

The scratch store is seeded through `demandUnifyRoot`, so a lambda right-hand
side takes its type from the demand. `Engine.clearedAux` is applied on entry,
because the item's variables mean nothing in the scratch store.

-}
retranslateWithTag : Int -> Maybe ( Name, TypeIds.SrcLambdaId, Int ) -> TOpt.Expr TypeIds.MVarId -> Mono.MonoType -> Step Mono.MonoExpr
retranslateWithTag instTag retranslating defBody instType sOuter =
    let
        ( known, s0 ) =
            knownVariables sOuter

        clearedA =
            Engine.clearedAux s0.itemAux

        sFresh =
            { s0 | store = Engine.freshStore, memo = Dict.empty, revMemo = Array.empty, itemAux = { clearedA | currentLocalInstance = instTag, retranslating = retranslating } }

        step =
            \sx -> translate defBody (seedVariables known (demandUnifyRoot (TOpt.typeOf defBody) instType defBody sx))
    in
    case step sFresh of
        ( monoExpr, s1 ) ->
            ( monoExpr, { s1 | store = s0.store, memo = s0.memo, revMemo = s0.revMemo, itemAux = Engine.restoredAux s0.itemAux s1.itemAux } )


{-| Notes that the code translated from here on is inside a definition of type `canType`, whose
type variables are fixed there.
-}
encloses : Can.Type TypeIds.MVarId -> Engine.S -> Engine.S
encloses canType s =
    case TypeSubst.collectMVarIds canType [] of
        [] ->
            s

        ids ->
            let
                aux =
                    s.itemAux
            in
            { s | itemAux = { aux | enclosing = List.foldl (\i acc -> Dict.insert (Engine.mvarIdKey i) i acc) aux.enclosing ids } }


{-| Returns what the item's store knows of the type variables of the enclosing definitions and of
the extensions of records, for a scratch store to start from (`seedVariables`).

A variable that is only known to be a number is among them. It will be an `Int` at the end, but in
the scratch store it would be a variable of an unknown type, and one value of the inner definition
could then be an `Int` in one place and a boxed value in another.

-}
knownVariables : Engine.S -> ( List ( TypeIds.MVarId, Mono.MonoType ), Engine.S )
knownVariables s0 =
    Dict.foldl
        (\key var ( acc, s ) ->
            case classifyAs Mono.tkClassMisc (Can.TVar var) s of
                ( Mono.MVar _ Mono.CEcoValue, s1 ) ->
                    ( acc, s1 )

                ( Mono.MRecord fields, s1 ) ->
                    ( ( var, Mono.MRecord fields ) :: acc, s1 )

                ( t, s1 ) ->
                    if Dict.member key s0.itemAux.enclosing then
                        ( ( var, t ) :: acc, s1 )

                    else
                        ( acc, s1 )
        )
        ( [], s0 )
        (Dict.union s0.itemAux.enclosing s0.itemAux.extVars)


{-| Gives the type variables that `knownVariables` found their types, in the scratch store an inner
definition is translated in. A scratch store starts without them, and a part of the inner definition
that has such a variable, and that neither its own type nor a variable in scope fixes, would be seen
to have an unknown type.
-}
seedVariables : List ( TypeIds.MVarId, Mono.MonoType ) -> Engine.S -> Engine.S
seedVariables known s0 =
    List.foldl
        (\( id, t ) s ->
            case Store.loadTypeS (Can.TVar id) s of
                ( var, s1 ) ->
                    case Store.monoTypeToVarS t s1 of
                        ( tVar, s2 ) ->
                            unifyStepBestEffort var tVar s2
        )
        s0
        known


{-| Tells whether a `let` definition of type `defCanType` should be specialized
per use type as a number: its type has a free variable constrained to `number`
in the type checker's super table, and its classified type is a numeric shape
(`isNumericFixableShape`) that still holds an unresolved `number` variable. A
classified type with none, such as `Dict Int String` in a specialization where
the variable is already decided, is not eligible: a use that takes its type from
a fresh copy of the binding's could then be given another type than the one
decided.
-}
isNumberMultiEligible : Can.Type TypeIds.MVarId -> Step Bool
isNumberMultiEligible defCanType s0 =
    case hasNumberVar defCanType s0 of
        ( True, s1 ) ->
            case classifyAs Mono.tkClassLet defCanType s1 of
                ( t, s2 ) ->
                    ( isNumericFixableShape t && containsCNumber t, s2 )

        ( False, s1 ) ->
            ( False, s1 )


{-| Tells whether any free type variable of a canonical type is constrained
to `number` in the type checker's super table.
-}
hasNumberVar : Can.Type TypeIds.MVarId -> Step Bool
hasNumberVar defCanType s =
    ( List.any (\id -> Engine.classOf id s.env == Just Vars.Number) (KernelAbi.freeVarIds defCanType [])
    , s
    )


{-| Tells whether a type is one a let-bound number can be specialized at per
use: `Int`, `Float`, a `number` variable, a tuple or non-empty record made only
of such types, a list of one, or a custom type with at least one such argument
and no other argument that mentions a number.
-}
isNumericFixableShape : Mono.MonoType -> Bool
isNumericFixableShape monoType =
    case monoType of
        Mono.MInt ->
            True

        Mono.MFloat ->
            True

        Mono.MVar _ Mono.CNumber ->
            True

        Mono.MTuple elems ->
            List.all (\child -> isNumericFixableShape (Hash.value child)) (Mono.tupleToList elems)

        Mono.MRecord fields ->
            not (Dict.isEmpty fields) && List.all (\child -> isNumericFixableShape (Hash.value child)) (Dict.values fields)

        Mono.MList elem ->
            isNumericFixableShape (Hash.value elem)

        Mono.MCustom _ _ args ->
            List.any (\child -> isNumericFixableShape (Hash.value child)) args
                && List.all (\a -> isNumericFixableShape (Hash.value a) || not (monoTypeMentionsNumeric (Hash.value a))) args

        _ ->
            False


{-| Tells whether a type contains `Int`, `Float` or a `number` variable
anywhere.
-}
monoTypeMentionsNumeric : Mono.MonoType -> Bool
monoTypeMentionsNumeric mt =
    case mt of
        Mono.MInt ->
            True

        Mono.MFloat ->
            True

        Mono.MVar _ Mono.CNumber ->
            True

        Mono.MList t ->
            monoTypeMentionsNumeric (Hash.value t)

        Mono.MTuple ts ->
            List.any (\child -> monoTypeMentionsNumeric (Hash.value child)) (Mono.tupleToList ts)

        Mono.MRecord fields ->
            Dict.foldl (\_ t acc -> acc || monoTypeMentionsNumeric (Hash.value t)) False fields

        Mono.MCustom _ _ args ->
            List.any (\child -> monoTypeMentionsNumeric (Hash.value child)) args

        Mono.MFunction _ args r ->
            List.any (\child -> monoTypeMentionsNumeric (Hash.value child)) args || monoTypeMentionsNumeric (Hash.value r)

        _ ->
            False



-- ====== RECORD ACCESS ======


{-| Translates a field access.

When the record is a let-bound number value being specialized per use and the
access's classified type is `Int` or `Float`, the record's eager type with this
field set to that type (`refineRootInstance`) is recorded as an instance of the
record, and the access reads from that instance. Each access thus picks its own
instance; flowing the type through the store instead would reach the other
uses, which share type variables. Otherwise the access is translated by
`genericAccess`.

-}
translateAccess : TOpt.Expr TypeIds.MVarId -> Name -> TOpt.Meta TypeIds.MVarId -> Step Mono.MonoExpr
translateAccess record fieldName meta s0 =
    case accessedLocalName record of
        Just rname ->
            case Engine.numberMultiRootType rname s0 of
                ( Just eagerRootType, s1 ) ->
                    case classifyAs Mono.tkClassMisc meta.tipe s1 of
                        ( demand, s2 ) ->
                            if demand == Mono.MFloat || demand == Mono.MInt then
                                case refineRootInstance eagerRootType (TOpt.Field fieldName (TOpt.Root rname)) demand s2 of
                                    ( Just refinedRootType, s3 ) ->
                                        case Engine.recordNumberInstance rname refinedRootType s3 of
                                            ( ( freshName, instType ), s4 ) ->
                                                ( Mono.MonoRecordAccess (Mono.MonoVarLocal freshName instType) fieldName demand, s4 )

                                    ( Nothing, s3 ) ->
                                        genericAccess record fieldName meta s3

                            else
                                genericAccess record fieldName meta s2

                ( Nothing, s1 ) ->
                    genericAccess record fieldName meta s1

        Nothing ->
            genericAccess record fieldName meta s0


{-| Returns the name of the local an expression refers to, when it is a
reference to a local.
-}
accessedLocalName : TOpt.Expr TypeIds.MVarId -> Maybe Name
accessedLocalName record =
    case record of
        TOpt.VarLocal rname _ ->
            Just rname

        TOpt.TrackedVarLocal _ rname _ ->
            Just rname

        _ ->
            Nothing


{-| Translates a field access by connecting its type to the field's type in
the record's canonical type, translating the record, and choosing the type with
`refineAccessType`.
-}
genericAccess : TOpt.Expr TypeIds.MVarId -> Name -> TOpt.Meta TypeIds.MVarId -> Step Mono.MonoExpr
genericAccess record fieldName meta s0 =
    let
        sConn =
            case recordFieldCanType fieldName (TOpt.typeOf record) of
                Just fieldCan ->
                    connectTypes meta.tipe fieldCan s0

                Nothing ->
                    s0
    in
    case classifyAs Mono.tkClassMisc meta.tipe sConn of
        ( monoType, s1 ) ->
            case translate record s1 of
                ( monoRecord, s2 ) ->
                    ( Mono.MonoRecordAccess monoRecord
                        fieldName
                        (refineAccessType s2.env.lss.enabled monoType (Mono.typeOf monoRecord) fieldName)
                    , s2
                    )



-- ====== DESTRUCTURING ======


{-| Translates a destructuring that binds one name.

The destructor's canonical type is remembered under the bound name, until the
destructuring ends (`Engine.closeBinding`). Where the
root is bound by a `let` that `translateLocalMultiLet` handles and the path is of
tuple elements and record fields, it is also connected to the type of the slot it
reads. A later call of a function bound this way (`appShapeConnect`) can then
carry its argument types back to the value it was taken from.

-}
generalDestruct : TOpt.Destructor TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId -> TOpt.Meta TypeIds.MVarId -> Step Mono.MonoExpr
generalDestruct ((TOpt.Destructor dname0 _ dmeta0) as destructor) body meta s0 =
    let
        (TOpt.Destructor _ dpath0 _) =
            destructor

        s1 =
            { s0 | derivedDestructors = Dict.insert dname0 dmeta0.tipe s0.derivedDestructors }

        s2 =
            case Dict.get (pathRootName dpath0) s1.localCanTypes |> Maybe.andThen (\rootCan -> canSlotForPath rootCan dpath0) of
                Just slotCan ->
                    connectTypes dmeta0.tipe slotCan s1

                Nothing ->
                    s1
    in
    generalDestructBody destructor body meta s2


{-| Translates the destructor (`specializeDestructor`), binds its name at
the destructor's type, and translates the body. The node's type is the
classified one, or the body's type where that has a type variable.

Where the destructor's type has a type variable, as that of `get` in
`let ( get, set ) = ( .a, \\x m -> { m | a = x } ) in get r`, the uses in the body close it
(`appShapeConnect`). The destructor is then translated once more after the body, and
the first translation is dropped with the state it left.

-}
generalDestructBody : TOpt.Destructor TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId -> TOpt.Meta TypeIds.MVarId -> Step Mono.MonoExpr
generalDestructBody destructor body meta s0 =
    case classifyAs Mono.tkClassDestr meta.tipe s0 of
        ( monoType0, s1 ) ->
            case specializeDestructor destructor s1 of
                ( (Mono.MonoDestructor name _ destructorType) as monoDestructor, s2 ) ->
                    let
                        inBody s =
                            Engine.scoped (\sx -> translate body (Engine.insertVar name destructorType sx)) s

                        finish destr monoBody =
                            Mono.MonoDestruct destr
                                monoBody
                                (if Mono.containsAnyMVar monoType0 then
                                    Mono.typeOf monoBody

                                 else
                                    monoType0
                                )
                    in
                    if Mono.containsAnyMVar destructorType then
                        -- Only the uses in the body say what the open type is, so the destructor waits for them.
                        case inBody s1 of
                            ( monoBody, s3 ) ->
                                case specializeDestructor destructor s3 of
                                    ( closedDestructor, s4 ) ->
                                        ( finish closedDestructor monoBody, s4 )

                    else
                        case inBody s2 of
                            ( monoBody, s3 ) ->
                                ( finish monoDestructor monoBody, s3 )


{-| Translates a destructuring of a number slot, a scalar or a compound with a
`number` variable, out of a let-bound number value that is being specialized
per use.

The bound name is itself treated as a number specialized per use, and the body
is translated first, each use recording its type. For each recorded type, an
instance of the root with this slot set to that type (`refineRootInstance`) is
recorded on the root, and a destructor reading from that root instance is emitted
under the instance's name. The destructor for the bare name is emitted only when
the body still refers to it.

The type of the bound name is noted (`withBoundType`), so that a use as an argument keeps
the type variables that belong to an enclosing definition. In

    f x o =
        let
            ( p, q ) =
                ( x, o )

            g w =
                2
        in
        g q + x

the call `g q` does not say what `q` is, but a use of `f` does.

-}
specializeNumberDestruct : Name -> TOpt.Path -> TOpt.Meta TypeIds.MVarId -> Name -> Mono.MonoType -> TOpt.Expr TypeIds.MVarId -> Step Mono.MonoExpr
specializeNumberDestruct dname path dmeta rootName eagerRootType body s0 =
    case classifyAs Mono.tkClassDestr dmeta.tipe s0 of
        ( eagerLeaf, s1 ) ->
            case
                Engine.withNumberMulti dname
                    (\sp ->
                        case Engine.recordNumberInstance dname eagerLeaf sp of
                            ( _, s2 ) ->
                                Engine.scoped (\sx -> translate body (Engine.insertVar dname eagerLeaf sx)) s2
                    )
                    (withBoundType dname dmeta.tipe s1)
            of
                ( ( monoBody, entry ), s4 ) ->
                    let
                        dnameUsed =
                            exprReferencesLocal dname monoBody

                        instances =
                            List.filter (\i -> i.freshName /= dname || dnameUsed) (Mono.specMapValues entry.instances)
                    in
                    case Engine.traverse (buildRefinedDestructor rootName eagerRootType path) instances s4 of
                        ( maybeDestructors, s5 ) ->
                            let
                                destructors =
                                    List.filterMap identity maybeDestructors
                            in
                            ( List.foldl (\md acc -> Mono.MonoDestruct md acc (Mono.typeOf acc)) monoBody (List.reverse destructors)
                            , s5
                            )


{-| Builds, for one recorded instance of a destructured name, the root
instance with this slot set to the instance's type, records it on the root, and
returns a destructor under the instance's name that reads from it.
Returns `Nothing` when the slot cannot be set (`refineRootInstance`).
-}
buildRefinedDestructor : Name -> Mono.MonoType -> TOpt.Path -> Engine.NumberInstance -> Step (Maybe Mono.MonoDestructor)
buildRefinedDestructor rootName eagerRootType path inst s0 =
    case refineRootInstance eagerRootType path inst.monoType s0 of
        ( Just refinedRootType, s1 ) ->
            case Engine.recordNumberInstance rootName refinedRootType s1 of
                ( ( freshRootName, _ ), s2 ) ->
                    case specializePath (replacePathRoot freshRootName path) (Engine.insertVar freshRootName refinedRootType s2) of
                        ( monoPath, s3 ) ->
                            let
                                dtype =
                                    Mono.getMonoPathType monoPath
                            in
                            ( Just (Mono.MonoDestructor inst.freshName monoPath dtype)
                            , Engine.insertVar inst.freshName dtype s3
                            )

        ( Nothing, s1 ) ->
            ( Nothing, s1 )


{-| Returns `container` with the slot `path` selects (a tuple element, record
field, constructor field or unboxed value) replaced by `leaf`. Other slots
change where they depend on the same type: a `number` variable of a replaced
tuple element or record field is replaced in them too (`bindNumberVars`). A
constructor field may have any declared type: the type arguments it mentions are
rebound to the parts of `leaf` at the same positions (`rebindTypeArgs`). A
list's head slot sets the type of every element (`replaceListSlot`). Returns
`Nothing` for a path it cannot follow, or where a constructor field's declared
type or a list's tail does not match `leaf`.
-}
refineRootInstance : Mono.MonoType -> TOpt.Path -> Mono.MonoType -> Step (Maybe Mono.MonoType)
refineRootInstance container path leaf s0 =
    case path of
        TOpt.Root _ ->
            ( Just leaf, s0 )

        TOpt.Index idx hint subPath ->
            navigateType container subPath s0
                |> andThenFound
                    (\subC ->
                        case hint of
                            TOpt.HintCustom ctorName ->
                                replaceCustomSlot ctorName (Index.toMachine idx) subC leaf

                            TOpt.HintList ->
                                Tuple.pair (replaceListSlot subC (Index.toMachine idx) leaf)

                            _ ->
                                Tuple.pair (replaceIndexSlot subC (Index.toMachine idx) leaf)
                    )
                |> andThenFound (refineRootInstance container subPath)

        TOpt.Field fieldName subPath ->
            navigateType container subPath s0
                |> andThenFound (\subC -> Tuple.pair (replaceRecordSlot subC fieldName leaf))
                |> andThenFound (refineRootInstance container subPath)

        TOpt.Unbox subPath ->
            navigateType container subPath s0
                |> andThenFound (\subC -> replaceUnboxSlot subC leaf)
                |> andThenFound (refineRootInstance container subPath)


{-| Goes on with `next` when the step before found something, keeping its state
either way, so that a lookup that found nothing is still noted
(`Engine.unionOf`).
-}
andThenFound : (a -> Step (Maybe b)) -> ( Maybe a, Engine.S ) -> ( Maybe b, Engine.S )
andThenFound next ( found, s ) =
    case found of
        Just x ->
            next x s

        Nothing ->
            ( Nothing, s )


{-| Returns the type of a let-bound number root `eagerRootType` whose slot
`path` has the compound numeric type `leaf`, such as a list's tail at
`List Float`, when that differs from the root's eager type; `Nothing` for a
scalar slot, a slot that still has a `number` variable, one whose type is not a
numeric shape (`isNumericFixableShape`), one the root cannot be refined at, or
one already of the eager type.
-}
refinedSlotRoot : Mono.MonoType -> TOpt.Path -> Mono.MonoType -> Step (Maybe Mono.MonoType)
refinedSlotRoot eagerRootType path leaf s0 =
    if isScalarNumber leaf || mentionsNumberVar leaf || not (isNumericFixableShape leaf) then
        ( Nothing, s0 )

    else
        refineRootInstance eagerRootType path leaf s0
            |> andThenFound
                (\refined ->
                    if refined == eagerRootType then
                        Tuple.pair Nothing

                    else
                        Tuple.pair (Just refined)
                )


{-| Returns the list type `container` with the slot `idx` of a cons cell set
to `leaf`: slot 0 is the head, so the list becomes a list of `leaf`; slot 1 is
the tail, which `leaf` replaces when it is itself a list. A list's elements all
have one type, so setting one element sets them all. `Nothing` when
`container` is not a list or the slot does not fit.
-}
replaceListSlot : Mono.MonoType -> Int -> Mono.MonoType -> Maybe Mono.MonoType
replaceListSlot container idx leaf =
    case ( container, idx, leaf ) of
        ( Mono.MList _, 0, _ ) ->
            Just (Mono.mList leaf)

        ( Mono.MList _, 1, Mono.MList _ ) ->
            Just leaf

        _ ->
            Nothing


{-| Returns the custom type `container` with the type arguments that
constructor `ctorName`'s field `idx` mentions rebound so that the field's type
becomes `leaf` (`rebindTypeArgs`); `Nothing` when the field is missing or
`leaf` does not match the field's declared shape.
-}
replaceCustomSlot : Name -> Int -> Mono.MonoType -> Mono.MonoType -> Step (Maybe Mono.MonoType)
replaceCustomSlot ctorName idx container leaf s0 =
    case container of
        Mono.MCustom home typeName typeArgs ->
            Engine.unionOf home typeName s0
                |> Tuple.mapFirst
                    (Maybe.andThen
                        (\(Can.Union unionData) ->
                            findCtorArg ctorName idx unionData.alts
                                |> Maybe.andThen (\fieldCanType -> rebindTypeArgs home typeName unionData.vars (List.map Hash.value typeArgs) fieldCanType leaf)
                        )
                    )

        _ ->
            ( Nothing, s0 )


{-| Returns `MCustom home typeName` with each parameter that the declared field
type `fieldCanType` mentions set to the type `leaf` gives it there, other
arguments unchanged. `Nothing` when `leaf` does not match the field's shape or
gives one parameter two different types.
-}
rebindTypeArgs : ModuleName.Canonical -> Name -> List Name -> List Mono.MonoType -> Can.Type Name -> Mono.MonoType -> Maybe Mono.MonoType
rebindTypeArgs home typeName vars typeArgs fieldCanType leaf =
    matchParams fieldCanType leaf Dict.empty
        |> Maybe.map
            (\bound ->
                Mono.mCustom home
                    typeName
                    (List.map2 (\v t -> Dict.get v bound |> Maybe.withDefault t) vars typeArgs)
            )


{-| Binds the type variables of a declared type to the parts of `mono` at the
same positions; a function type binds through its parameters and result, its
mono stages peeled one parameter at a time. `Nothing` on a conflicting binding
or a shape mismatch. The check of the shape is partial: the names of types are
not compared, so a declared type without arguments matches `Int` and a record
alike.
-}
matchParams : Can.Type Name -> Mono.MonoType -> Dict.Dict Name Mono.MonoType -> Maybe (Dict.Dict Name Mono.MonoType)
matchParams canType mono acc =
    let
        matchList cs ms a =
            if List.length cs == List.length ms then
                List.foldl (\( c, m ) -> Maybe.andThen (matchParams c (Hash.value m))) (Just a) (List.map2 Tuple.pair cs ms)

            else
                Nothing
    in
    case ( canType, mono ) of
        ( Can.TVar n, _ ) ->
            case Dict.get n acc of
                Nothing ->
                    Just (Dict.insert n mono acc)

                Just prev ->
                    if prev == mono then
                        Just acc

                    else
                        Nothing

        ( Can.TType _ _ args, Mono.MCustom _ _ margs ) ->
            matchList args margs acc

        ( Can.TType _ _ [ a ], Mono.MList m ) ->
            matchParams a (Hash.value m) acc

        ( Can.TType _ _ [], _ ) ->
            Just acc

        ( Can.TTuple a b rest, Mono.MTuple ms ) ->
            matchList (a :: b :: Maybe.toList rest) (Mono.tupleToList ms) acc

        ( Can.TUnit, _ ) ->
            Just acc

        ( Can.TRecord fields _, Mono.MRecord mfields ) ->
            Dict.foldl
                (\fname (Can.FieldType _ ft) ma ->
                    case Dict.get fname mfields of
                        Just mf ->
                            Maybe.andThen (matchParams ft (Hash.value mf)) ma

                        Nothing ->
                            Nothing
                )
                (Just acc)
                fields

        ( Can.TLambda _ a b, Mono.MFunction anno (m :: ms) r ) ->
            matchParams a (Hash.value m) acc
                |> Maybe.andThen
                    (matchParams b
                        (if List.isEmpty ms then
                            Hash.value r

                         else
                            Mono.mFunction anno (List.map Hash.value ms) (Hash.value r)
                        )
                    )

        ( Can.TAlias _ _ args (Can.Holey inner), _ ) ->
            -- Declared field types hold only `Holey` aliases; `Filled` ones come from the type solver.
            -- Match the body with the formals, then each argument with its formal's binding.
            matchParams inner mono Dict.empty
                |> Maybe.andThen
                    (\formals ->
                        List.foldl
                            (\( formal, argT ) ma ->
                                case Dict.get formal formals of
                                    Just m ->
                                        Maybe.andThen (matchParams argT m) ma

                                    Nothing ->
                                        ma
                            )
                            (Just acc)
                            args
                    )

        _ ->
            Nothing


{-| Returns the custom type `container` with the type arguments its single
constructor's single field mentions rebound so that the field's type becomes
`leaf` (`rebindTypeArgs`); `Nothing` when the type is not such a wrapper or
`leaf` does not match the field's declared shape.
-}
replaceUnboxSlot : Mono.MonoType -> Mono.MonoType -> Step (Maybe Mono.MonoType)
replaceUnboxSlot container leaf s0 =
    case container of
        Mono.MCustom home typeName typeArgs ->
            Engine.unionOf home typeName s0
                |> Tuple.mapFirst
                    (Maybe.andThen
                        (\((Can.Union unionData) as union) ->
                            onlyField union
                                |> Maybe.andThen (\fieldCanType -> rebindTypeArgs home typeName unionData.vars (List.map Hash.value typeArgs) fieldCanType leaf)
                        )
                    )

        _ ->
            ( Nothing, s0 )


{-| Returns the declared type of the single field of a custom type with one
constructor of one field.
-}
onlyField : Can.Union -> Maybe (Can.Type Name)
onlyField (Can.Union unionData) =
    case unionData.alts of
        [ Can.Ctor c ] ->
            case c.args of
                [ fieldCanType ] ->
                    Just fieldCanType

                _ ->
                    Nothing

        _ ->
            Nothing


{-| Returns the type of the slot `path` selects in `container`, or `Nothing` for
a list path or a path it cannot follow. A constructor field's type is its
declared type instantiated at `container`'s type arguments. A record field step
is one of the steps it does not follow.
-}
navigateType : Mono.MonoType -> TOpt.Path -> Step (Maybe Mono.MonoType)
navigateType container path s0 =
    case path of
        TOpt.Root _ ->
            ( Just container, s0 )

        TOpt.Index idx hint subPath ->
            navigateType container subPath s0
                |> andThenFound
                    (\c ->
                        case hint of
                            TOpt.HintCustom ctorName ->
                                customSlot ctorName (Index.toMachine idx) c

                            TOpt.HintList ->
                                Tuple.pair Nothing

                            _ ->
                                Tuple.pair (tupleSlot c (Index.toMachine idx))
                    )

        TOpt.Unbox subPath ->
            navigateType container subPath s0 |> andThenFound unboxSlot

        _ ->
            ( Nothing, s0 )


{-| Returns the type of constructor `ctorName`'s field `idx` in the custom
type `container`: its declared type instantiated at `container`'s type
arguments (`Analysis.instantiateCtorField`).
-}
customSlot : Name -> Int -> Mono.MonoType -> Step (Maybe Mono.MonoType)
customSlot ctorName idx container s0 =
    case container of
        Mono.MCustom home typeName typeArgs ->
            Engine.unionOf home typeName s0
                |> Tuple.mapFirst
                    (Maybe.andThen
                        (\(Can.Union unionData) ->
                            findCtorArg ctorName idx unionData.alts
                                |> Maybe.map (Analysis.instantiateCtorField unionData.vars (List.map Hash.value typeArgs))
                        )
                    )

        _ ->
            ( Nothing, s0 )


{-| Returns the type of the single field of a custom type with one
constructor of one field: its declared type instantiated at the type's
arguments (`Analysis.instantiateCtorField`).
-}
unboxSlot : Mono.MonoType -> Step (Maybe Mono.MonoType)
unboxSlot container s0 =
    case container of
        Mono.MCustom home typeName typeArgs ->
            Engine.unionOf home typeName s0
                |> Tuple.mapFirst
                    (Maybe.andThen
                        (\((Can.Union unionData) as union) ->
                            Maybe.map (Analysis.instantiateCtorField unionData.vars (List.map Hash.value typeArgs)) (onlyField union)
                        )
                    )

        _ ->
            ( Nothing, s0 )


{-| Returns the type of tuple element `i`.
-}
tupleSlot : Mono.MonoType -> Int -> Maybe Mono.MonoType
tupleSlot t i =
    case t of
        Mono.MTuple elems ->
            Maybe.map Hash.value (List.head (List.drop i (Mono.tupleToList elems)))

        _ ->
            Nothing


{-| Returns the tuple type with element `i` replaced by `leaf`, and with the
`number` variables of the old element replaced in the other elements too
(`bindNumberVars`), or `Nothing` when `i` is out of range or the type is not a
tuple.
-}
replaceIndexSlot : Mono.MonoType -> Int -> Mono.MonoType -> Maybe Mono.MonoType
replaceIndexSlot t i leaf =
    case t of
        Mono.MTuple elems ->
            case List.head (List.drop i (Mono.tupleToList elems)) of
                Just old ->
                    Just
                        (substNumberVars (bindNumberVars (Hash.value old) leaf Dict.empty)
                            (Mono.mTuple
                                (Mono.tupleIndexedMap
                                    (\j x ->
                                        if j == i then
                                            leaf

                                        else
                                            Hash.value x
                                    )
                                    elems
                                )
                            )
                        )

                Nothing ->
                    Nothing

        _ ->
            Nothing


{-| Returns the record type with field `f` set to `leaf`, adding it if it is
missing. The `number` variables of the field's old type are replaced in the
other fields too (`bindNumberVars`). `Nothing` when the type is not a record.
-}
replaceRecordSlot : Mono.MonoType -> String -> Mono.MonoType -> Maybe Mono.MonoType
replaceRecordSlot t f leaf =
    case t of
        Mono.MRecord fields ->
            let
                bindings =
                    case Dict.get f fields of
                        Just old ->
                            bindNumberVars (Hash.value old) leaf Dict.empty

                        Nothing ->
                            Dict.empty
            in
            Just (substNumberVars bindings (Mono.mRecord (Dict.insert f leaf (Dict.map (\_ ft -> Hash.value ft) fields))))

        _ ->
            Nothing


{-| Adds to `acc` a binding for each `number` variable of `old` to the part of
`new` at the same position, so that a slot refined to `new` can carry the
choice to the other slots of its container that share the variable: in
`( number, number )`, refining the first element to `Float` makes the second
one `Float` too. A variable already bound keeps its first binding, and a
position where the two shapes differ binds nothing.
-}
bindNumberVars : Mono.MonoType -> Mono.MonoType -> Dict.Dict Int Mono.MonoType -> Dict.Dict Int Mono.MonoType
bindNumberVars old new acc =
    case ( old, new ) of
        ( Mono.MVar id Mono.CNumber, _ ) ->
            let
                key =
                    Id.toComparable id
            in
            if new == old || Dict.member key acc then
                acc

            else
                Dict.insert key new acc

        ( Mono.MList a, Mono.MList b ) ->
            bindNumberVars (Hash.value a) (Hash.value b) acc

        ( Mono.MTuple xs, Mono.MTuple ys ) ->
            bindNumberVarsList (Mono.tupleToList xs) (Mono.tupleToList ys) acc

        ( Mono.MRecord fa, Mono.MRecord fb ) ->
            Dict.foldl
                (\k ta a ->
                    case Dict.get k fb of
                        Just tb ->
                            bindNumberVars (Hash.value ta) (Hash.value tb) a

                        Nothing ->
                            a
                )
                acc
                fa

        ( Mono.MCustom h1 n1 xs, Mono.MCustom h2 n2 ys ) ->
            if h1 == h2 && n1 == n2 then
                bindNumberVarsList xs ys acc

            else
                acc

        ( Mono.MFunction _ xs r1, Mono.MFunction _ ys r2 ) ->
            if List.length xs == List.length ys then
                bindNumberVars (Hash.value r1) (Hash.value r2) (bindNumberVarsList xs ys acc)

            else
                acc

        _ ->
            acc


{-| Does `bindNumberVars` pairwise over two lists of the same length, and
nothing when the lengths differ.
-}
bindNumberVarsList : List (Hashed Mono.MonoType) -> List (Hashed Mono.MonoType) -> Dict.Dict Int Mono.MonoType -> Dict.Dict Int Mono.MonoType
bindNumberVarsList xs ys acc =
    if List.length xs == List.length ys then
        List.foldl (\( x, y ) a -> bindNumberVars (Hash.value x) (Hash.value y) a) acc (List.map2 Tuple.pair xs ys)

    else
        acc


{-| Replaces each `number` variable bound in `bindings` by its binding,
everywhere in a type.
-}
substNumberVars : Dict.Dict Int Mono.MonoType -> Mono.MonoType -> Mono.MonoType
substNumberVars bindings t =
    if Dict.isEmpty bindings then
        t

    else
        case t of
            Mono.MVar id Mono.CNumber ->
                Maybe.withDefault t (Dict.get (Id.toComparable id) bindings)

            Mono.MList e ->
                Mono.mList (substNumberVars bindings (Hash.value e))

            Mono.MTuple es ->
                Mono.mTuple (Mono.tupleMap (\child -> substNumberVars bindings (Hash.value child)) es)

            Mono.MRecord fields ->
                Mono.mRecord (Dict.map (\_ ft -> substNumberVars bindings (Hash.value ft)) fields)

            Mono.MCustom home name args ->
                Mono.mCustom home name (List.map (\child -> substNumberVars bindings (Hash.value child)) args)

            Mono.MFunction anno args r ->
                Mono.mFunction anno (List.map (\child -> substNumberVars bindings (Hash.value child)) args) (substNumberVars bindings (Hash.value r))

            _ ->
                t


{-| Returns the canonical type of the slot a destructor path selects, for
paths made of tuple elements and record fields; `Nothing` for any other step.
-}
canSlotForPath : Can.Type TypeIds.MVarId -> TOpt.Path -> Maybe (Can.Type TypeIds.MVarId)
canSlotForPath rootCan path =
    case path of
        TOpt.Root _ ->
            Just rootCan

        TOpt.Index idx _ sub ->
            canSlotForPath rootCan sub
                |> Maybe.andThen tupleSlotCanTypes
                |> Maybe.andThen (\slots -> List.head (List.drop (Index.toMachine idx) slots))

        TOpt.Field f sub ->
            canSlotForPath rootCan sub
                |> Maybe.andThen (recordFieldCanType f)

        _ ->
            Nothing


{-| Returns the name of the variable a destructor path starts from.
-}
pathRootName : TOpt.Path -> Name
pathRootName path =
    case path of
        TOpt.Root name ->
            name

        TOpt.Index _ _ sub ->
            pathRootName sub

        TOpt.Field _ sub ->
            pathRootName sub

        TOpt.Unbox sub ->
            pathRootName sub


{-| Returns the path with its root variable replaced by `newName`.
-}
replacePathRoot : Name -> TOpt.Path -> TOpt.Path
replacePathRoot newName path =
    case path of
        TOpt.Root _ ->
            TOpt.Root newName

        TOpt.Index i h sub ->
            TOpt.Index i h (replacePathRoot newName sub)

        TOpt.Field f sub ->
            TOpt.Field f (replacePathRoot newName sub)

        TOpt.Unbox sub ->
            TOpt.Unbox (replacePathRoot newName sub)


{-| Tells whether a type has a `number` variable anywhere: a slot such as
`( number, Int )`, `List number` or `{ v : number }` that a number root's
uses still have to decide.
-}
mentionsNumberVar : Mono.MonoType -> Bool
mentionsNumberVar mt =
    case mt of
        Mono.MVar _ Mono.CNumber ->
            True

        Mono.MList t ->
            mentionsNumberVar (Hash.value t)

        Mono.MTuple ts ->
            List.any (\child -> mentionsNumberVar (Hash.value child)) (Mono.tupleToList ts)

        Mono.MRecord fields ->
            Dict.foldl (\_ t acc -> acc || mentionsNumberVar (Hash.value t)) False fields

        Mono.MCustom _ _ args ->
            List.any (\child -> mentionsNumberVar (Hash.value child)) args

        Mono.MFunction _ args r ->
            List.any (\child -> mentionsNumberVar (Hash.value child)) args || mentionsNumberVar (Hash.value r)

        _ ->
            False


{-| Tells whether a type is `Int`, `Float` or a `number` variable.
-}
isScalarNumber : Mono.MonoType -> Bool
isScalarNumber t =
    case t of
        Mono.MInt ->
            True

        Mono.MFloat ->
            True

        Mono.MVar _ Mono.CNumber ->
            True

        _ ->
            False


{-| Tells whether an expression refers to the local `name` without binding
it.
-}
exprReferencesLocal : Name -> Mono.MonoExpr -> Bool
exprReferencesLocal name expr =
    List.member name (Closure.findFreeLocals Set.empty expr)



-- ====== LET-BOUND FUNCTIONS ======


{-| Tells whether a canonical type contains an arrow anywhere, including in
an alias's arguments and its expansion.
-}
typeContainsCanLambda : Can.Type TypeIds.MVarId -> Bool
typeContainsCanLambda t =
    case t of
        Can.TLambda _ _ _ ->
            True

        Can.TType _ _ args ->
            List.any typeContainsCanLambda args

        Can.TRecord fields _ ->
            Dict.foldl (\_ (Can.FieldType _ ft) acc -> acc || typeContainsCanLambda ft) False fields

        Can.TTuple a b rest ->
            List.any typeContainsCanLambda (a :: b :: Maybe.toList rest)

        Can.TAlias _ _ args (Can.Filled inner) ->
            typeContainsCanLambda inner || List.any (\( _, at ) -> typeContainsCanLambda at) args

        Can.TAlias _ _ args (Can.Holey inner) ->
            typeContainsCanLambda inner || List.any (\( _, at ) -> typeContainsCanLambda at) args

        _ ->
            False


{-| Tells whether a canonical type is a function type, looking through
aliases.
-}
isFunctionType : Can.Type TypeIds.MVarId -> Bool
isFunctionType t =
    case t of
        Can.TLambda _ _ _ ->
            True

        Can.TAlias _ _ _ (Can.Filled inner) ->
            isFunctionType inner

        Can.TAlias _ _ _ (Can.Holey inner) ->
            isFunctionType inner

        _ ->
            False


{-| Translates a `let` that binds a function (or a value containing functions
with a free type variable), once per type the binding is used at.

The `let` body is translated first, each use recording the type it needs. Each
recorded type gets a definition (`f`, `f$1`, ...) whose right-hand side is
translated at that type in a scratch store (`buildLocalDefs`); a binding
the body never uses gets one definition at its classified type. With LSS on, the
uses are then given the lambda sets of their instance's definition
(`flushLocalMultiEnrich`). The `let`'s type is classified. It is the type the
body had before that overlay instead where classifying leaves a type variable,
or where the body's type has no `CEcoValue` variable and the two differ only as
`numericLeafOnlyDiff` allows.

-}
translateLocalMultiLet : Name -> TOpt.Expr TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId -> Can.Type TypeIds.MVarId -> Step Mono.MonoExpr
translateLocalMultiLet name defBody body letCanType s0 =
    translateLetUses name defBody body s0 |> finishLocalMultiLet name defBody letCanType


{-| Translates the body of a `let`, and returns it with the types that the uses of the
bound name recorded.
-}
translateLetUses : Name -> TOpt.Expr TypeIds.MVarId -> TOpt.Expr TypeIds.MVarId -> Step ( Mono.MonoExpr, Engine.NumberMultiEntry )
translateLetUses name defBody body s0 =
    let
        sA =
            { s0 | localCanTypes = Dict.insert name (TOpt.typeOf defBody) s0.localCanTypes }
    in
    Engine.withLocalMulti (rhsLamOf defBody)
        (rhsPapOf defBody sA)
        name
        (\sB ->
            case classifyAs Mono.tkClassLet (TOpt.typeOf defBody) sB of
                ( declType, s1 ) ->
                    -- Bound for readers other than a variable use, such as a destructor's root.
                    Engine.scoped (\sx -> translate body (Engine.insertVar name declType sx)) s1
        )
        sA


{-| Makes the definition of each recorded type and builds the `let`s around the translated
body, as `translateLocalMultiLet` describes.
-}
finishLocalMultiLet : Name -> TOpt.Expr TypeIds.MVarId -> Can.Type TypeIds.MVarId -> ( ( Mono.MonoExpr, Engine.NumberMultiEntry ), Engine.S ) -> ( Mono.MonoExpr, Engine.S )
finishLocalMultiLet name defBody letCanType ( ( monoBody0, entry0 ), s3 ) =
    let
        -- A copy of a function costs nothing when it runs, but one of a value is computed again.
        ( monoBody, entry ) =
            if exprIsLambda defBody then
                ( monoBody0, entry0 )

            else
                mergeInstances monoBody0 entry0
    in
    case buildLocalDefs name defBody entry s3 of
        ( instanceDefs, s4 ) ->
            case flushLocalMultiEnrich name entry instanceDefs monoBody s4 of
                ( monoBody1, s5 ) ->
                    case classifyAs Mono.tkClassLet letCanType s5 of
                        ( letType0, s6 ) ->
                            let
                                letType =
                                    if
                                        Mono.containsAnyMVar letType0
                                            || (not (monoTypeMentionsEco (Mono.typeOf monoBody)) && numericLeafOnlyDiff letType0 (Mono.typeOf monoBody))
                                    then
                                        Mono.typeOf monoBody

                                    else
                                        letType0
                            in
                            ( List.foldl (\d acc -> Mono.MonoLet d acc (Mono.typeOf acc)) monoBody1 (List.reverse instanceDefs)
                                |> retypeLet letType
                            , s6
                            )


{-| Drops the instances of a value that need no copy of their own, and gives their uses in
`body` the name and type of another instance:

  - one whose type is laid out like that of another one;
  - one whose type still has a type variable, when every use of it reads a field that has the same
    type in the other instance. In `( r.f 1, r.n )` the second use does not say what the type of
    `r.f` is.

A dropped instance's uses then count as uses of the other one, so each step starts afresh.

-}
mergeInstances : Mono.MonoExpr -> Engine.NumberMultiEntry -> ( Mono.MonoExpr, Engine.NumberMultiEntry )
mergeInstances body0 entry =
    let
        fits body inst target =
            (inst.ordinal /= target.ordinal)
                && (Mono.eqKeyLayout inst.monoType target.monoType
                        || (Mono.containsAnyMVar inst.monoType && onlyReadsFields inst target body)
                   )

        go body instances =
            case firstFit body instances (List.reverse instances) of
                Just ( inst, target ) ->
                    go (moveUses (Dict.singleton inst.freshName target) body)
                        (List.filter (\i -> i.ordinal /= inst.ordinal) instances)

                Nothing ->
                    ( body, instances )

        firstFit body instances candidates =
            case candidates of
                [] ->
                    Nothing

                inst :: rest ->
                    case List.filter (fits body inst) instances of
                        target :: _ ->
                            Just ( inst, target )

                        [] ->
                            firstFit body instances rest

        all =
            List.sortBy .ordinal (Mono.specMapValues entry.instances)

        ( merged, kept ) =
            go body0 all
    in
    if List.length kept == List.length all then
        ( body0, entry )

    else
        ( merged, { entry | instances = List.foldl (\i acc -> Mono.specMapInsert i.monoType i acc) Mono.specMapEmpty kept } )


{-| Tells whether each use of the instance `inst` in `body` reads a field whose type is the same in
the instance `target`. The use in the captures of a closure counts for those inside it.
-}
onlyReadsFields : Engine.NumberInstance -> Engine.NumberInstance -> Mono.MonoExpr -> Bool
onlyReadsFields inst target body =
    let
        isUse e =
            case e of
                Mono.MonoVarLocal n _ ->
                    n == inst.freshName

                _ ->
                    False

        count expr acc =
            case expr of
                Mono.MonoVarLocal n _ ->
                    if n == inst.freshName then
                        acc + 1

                    else
                        acc

                Mono.MonoRecordAccess record field t ->
                    if isUse record then
                        case target.monoType of
                            Mono.MRecord fields ->
                                case Dict.get field fields of
                                    Just ft ->
                                        if Mono.eqKeyLayout t (Hash.value ft) then
                                            acc - 1

                                        else
                                            acc

                                    Nothing ->
                                        acc

                            _ ->
                                acc

                    else
                        acc

                Mono.MonoClosure info _ _ ->
                    acc - List.length (List.filter (\( _, e, _ ) -> isUse e) info.captures)

                _ ->
                    acc
    in
    MonoTraverse.foldExpr count 0 body == 0


{-| Gives each use of an instance in `moved` the name and type of the instance it is mapped to,
also where a closure captures it. A closure that then captures one name twice keeps the first.
-}
moveUses : Dict.Dict Name Engine.NumberInstance -> Mono.MonoExpr -> Mono.MonoExpr
moveUses moved body =
    MonoTraverse.mapExpr
        (\expr ->
            case expr of
                Mono.MonoVarLocal n _ ->
                    Dict.get n moved |> Maybe.map (\i -> Mono.MonoVarLocal i.freshName i.monoType)

                Mono.MonoClosure info inner t ->
                    if List.any (\( n, _, _ ) -> Dict.member n moved) info.captures then
                        Just
                            (Mono.MonoClosure
                                { info
                                    | captures =
                                        List.foldl
                                            (\( n, e, u ) acc ->
                                                let
                                                    name =
                                                        Dict.get n moved |> Maybe.map .freshName |> Maybe.withDefault n
                                                in
                                                if List.any (\( other, _, _ ) -> other == name) acc then
                                                    acc

                                                else
                                                    ( name, e, u ) :: acc
                                            )
                                            []
                                            info.captures
                                            |> List.reverse
                                }
                                inner
                                t
                            )

                    else
                        Nothing

                _ ->
                    Nothing
        )
        body


{-| Returns the expression with the type of its outermost `MonoLet` replaced
by `letType`; any other expression is returned unchanged.
-}
retypeLet : Mono.MonoType -> Mono.MonoExpr -> Mono.MonoExpr
retypeLet letType expr =
    case expr of
        Mono.MonoLet d inner _ ->
            Mono.MonoLet d inner letType

        _ ->
            expr


{-| Returns, with LSS on, the `let` body with each use of a let-bound
function's instance given the lambda sets of that instance's right-hand side.
With LSS off the body is returned unchanged.

A use in the `let` body was translated before its instance's definition, so its
type can lack sets that the definition's type has. The value at the use is the
one the definition produces, so the definition's sets are overlaid onto the use
(`Mono.overlayAnnotations`, which keeps the use's structure). Uses are matched
by name, within the scope of the instance definitions (`olmChain`).

To walk each body once, a let-bound function that finds an enclosing entry on
the let-function stack does no walk. It adds its own instances, and those it
inherited, to that entry's pending set and returns the body unchanged. One that
finds the stack empty walks its body once (`overlayLocalMultiUses`). A group's
uses inside its own right-hand sides are not overlaid; uses of enclosing groups'
instances are.

-}
flushLocalMultiEnrich : Name -> Engine.NumberMultiEntry -> List Mono.MonoDef -> Mono.MonoExpr -> Step Mono.MonoExpr
flushLocalMultiEnrich defName entry instanceDefs monoBody s0 =
    if not s0.env.lss.enabled then
        ( monoBody, s0 )

    else
        let
            inherited =
                entry.pendingEnrich

            -- Not yet wrapped around `monoBody`, so a walk here binds them at the root.
            own =
                List.foldl
                    (\d acc ->
                        case d of
                            Mono.MonoDef n rhs ->
                                Dict.insert n ( defName, Mono.typeOf rhs ) acc

                            Mono.MonoTailDef _ _ _ ->
                                acc
                    )
                    Dict.empty
                    instanceDefs

            pending =
                Dict.union own inherited
        in
        if Dict.isEmpty pending then
            ( monoBody, s0 )

        else
            case s0.localMulti of
                top :: rest ->
                    ( monoBody, { s0 | localMulti = { top | pendingEnrich = Dict.union pending top.pendingEnrich } :: rest } )

                [] ->
                    let
                        rootEnv =
                            Dict.map (\_ ( _, t ) -> t) own
                    in
                    ( overlayLocalMultiUses pending rootEnv monoBody, enrichCensus pending rootEnv monoBody s0 )


{-| Returns `root` with the instance uses overlaid, as `flushLocalMultiEnrich`
describes. `groups` maps each recorded instance name to its function's name
and the type its right-hand side had when recorded; `env` holds the instance
bindings in scope at the root, with their types.
-}
overlayLocalMultiUses : Dict.Dict String ( String, Mono.MonoType ) -> Dict.Dict String Mono.MonoType -> Mono.MonoExpr -> Mono.MonoExpr
overlayLocalMultiUses groups env root =
    Maybe.withDefault root (olmExpr groups env root)


{-| Returns the expression with instance uses overlaid, or `Nothing` when it has
no use in scope and no chain of instance definitions, so that other subtrees are
not rebuilt. Either one counts as a change, even where the overlay leaves every
type as it was. A chain of one group's instance definitions brings that group's
bindings into scope for the body below it (`olmChain`, `olmGroup`).
-}
olmExpr : Dict.Dict String ( String, Mono.MonoType ) -> Dict.Dict String Mono.MonoType -> Mono.MonoExpr -> Maybe Mono.MonoExpr
olmExpr groups env expr =
    case expr of
        Mono.MonoVarLocal n t ->
            case Dict.get n env of
                Just src ->
                    Just (Mono.MonoVarLocal n (Mono.overlayAnnotations t src))

                Nothing ->
                    Nothing

        Mono.MonoLet def body t ->
            case olmChain groups expr of
                Just ( members, innerBody ) ->
                    Just (olmGroup groups env members innerBody)

                Nothing ->
                    case ( olmDef groups env def, olmExpr groups env body ) of
                        ( Nothing, Nothing ) ->
                            Nothing

                        ( md, mb ) ->
                            Just (Mono.MonoLet (Maybe.withDefault def md) (Maybe.withDefault body mb) t)

        Mono.MonoClosure info body t ->
            case ( olmCaptures groups env info.captures, olmExpr groups env body ) of
                ( Nothing, Nothing ) ->
                    Nothing

                ( mc, mb ) ->
                    Just (Mono.MonoClosure { info | captures = Maybe.withDefault info.captures mc } (Maybe.withDefault body mb) t)

        Mono.MonoCall region func args t info ->
            case ( olmExpr groups env func, olmList groups env args ) of
                ( Nothing, Nothing ) ->
                    Nothing

                ( mf, ma ) ->
                    Just (Mono.MonoCall region (Maybe.withDefault func mf) (Maybe.withDefault args ma) t info)

        Mono.MonoTailCall name args t ->
            Maybe.map (\a -> Mono.MonoTailCall name a t) (olmNamed groups env args)

        Mono.MonoIf branches final t ->
            case ( olmBranches groups env branches, olmExpr groups env final ) of
                ( Nothing, Nothing ) ->
                    Nothing

                ( mb, mf ) ->
                    Just (Mono.MonoIf (Maybe.withDefault branches mb) (Maybe.withDefault final mf) t)

        Mono.MonoDestruct path inner t ->
            Maybe.map (\i -> Mono.MonoDestruct path i t) (olmExpr groups env inner)

        Mono.MonoCase label scrutinee decider jumps t ->
            case ( olmDecider groups env decider, olmNamed groups env jumps ) of
                ( Nothing, Nothing ) ->
                    Nothing

                ( md, mj ) ->
                    Just (Mono.MonoCase label scrutinee (Maybe.withDefault decider md) (Maybe.withDefault jumps mj) t)

        Mono.MonoList region items t ->
            Maybe.map (\i -> Mono.MonoList region i t) (olmList groups env items)

        Mono.MonoRecordCreate fields t ->
            Maybe.map (\f -> Mono.MonoRecordCreate f t) (olmNamed groups env fields)

        Mono.MonoRecordAccess inner field t ->
            Maybe.map (\i -> Mono.MonoRecordAccess i field t) (olmExpr groups env inner)

        Mono.MonoRecordUpdate record updates t ->
            case ( olmExpr groups env record, olmNamed groups env updates ) of
                ( Nothing, Nothing ) ->
                    Nothing

                ( mr, mu ) ->
                    Just (Mono.MonoRecordUpdate (Maybe.withDefault record mr) (Maybe.withDefault updates mu) t)

        Mono.MonoTupleCreate region elements t ->
            let
                results =
                    Mono.tupleMap (\e -> ( e, olmExpr groups env e )) elements
            in
            if List.any (\( _, me ) -> me /= Nothing) (Mono.tupleToList results) then
                Just (Mono.MonoTupleCreate region (Mono.tupleMap (\( e, me ) -> Maybe.withDefault e me) results) t)

            else
                Nothing

        Mono.MonoLiteral _ _ ->
            Nothing

        Mono.MonoVarGlobal _ _ _ ->
            Nothing

        Mono.MonoVarKernel _ _ _ _ _ ->
            Nothing

        Mono.MonoUnit ->
            Nothing

        Mono.MonoAccessorValue _ _ _ ->
            Nothing


{-| Returns the longest chain of nested `let`s starting here whose
definitions are recorded instances of one group, top first, together with the
body below the chain. A definition belongs only when its right-hand side still
has the recorded type, since the same name in a sibling scope is a different
value. Returns `Nothing` when no chain starts here.
-}
olmChain : Dict.Dict String ( String, Mono.MonoType ) -> Mono.MonoExpr -> Maybe ( List ( Name, Mono.MonoExpr, Mono.MonoType ), Mono.MonoExpr )
olmChain groups expr =
    case expr of
        Mono.MonoLet (Mono.MonoDef n rhs) body t ->
            case Dict.get n groups of
                Just ( group, recordedType ) ->
                    if Mono.typeOf rhs == recordedType then
                        Just (olmChainGo groups group body [ ( n, rhs, t ) ])

                    else
                        Nothing

                Nothing ->
                    Nothing

        _ ->
            Nothing


{-| Extends a chain for `olmChain` while the next `let` belongs to `group`.
-}
olmChainGo : Dict.Dict String ( String, Mono.MonoType ) -> String -> Mono.MonoExpr -> List ( Name, Mono.MonoExpr, Mono.MonoType ) -> ( List ( Name, Mono.MonoExpr, Mono.MonoType ), Mono.MonoExpr )
olmChainGo groups group expr acc =
    case expr of
        Mono.MonoLet (Mono.MonoDef n rhs) body t ->
            case Dict.get n groups of
                Just ( g, recordedType ) ->
                    if g == group && Mono.typeOf rhs == recordedType then
                        olmChainGo groups group body (( n, rhs, t ) :: acc)

                    else
                        ( List.reverse acc, expr )

                Nothing ->
                    ( List.reverse acc, expr )

        _ ->
            ( List.reverse acc, expr )


{-| Rebuilds one group's chain of definitions over its body. The right-hand
sides are overlaid with the outer bindings only, the body with the group's own
bindings as well. The top `let` keeps its type; each lower one gets the type of
the body as overlaid with the group's bindings.
-}
olmGroup : Dict.Dict String ( String, Mono.MonoType ) -> Dict.Dict String Mono.MonoType -> List ( Name, Mono.MonoExpr, Mono.MonoType ) -> Mono.MonoExpr -> Mono.MonoExpr
olmGroup groups env members innerBody =
    let
        own =
            List.foldl (\( n, rhs, _ ) acc -> Dict.insert n (Mono.typeOf rhs) acc) Dict.empty members

        newBody =
            Maybe.withDefault innerBody (olmExpr groups (Dict.union own env) innerBody)

        memberType =
            case innerBody of
                Mono.MonoVarLocal n t ->
                    case Dict.get n own of
                        Just src ->
                            Mono.overlayAnnotations t src

                        Nothing ->
                            t

                other ->
                    Mono.typeOf other
    in
    olmRebuild groups env members newBody memberType True


{-| Wraps `body` in the group's `let`s for `olmGroup`, overlaying each
right-hand side with `env`.
-}
olmRebuild : Dict.Dict String ( String, Mono.MonoType ) -> Dict.Dict String Mono.MonoType -> List ( Name, Mono.MonoExpr, Mono.MonoType ) -> Mono.MonoExpr -> Mono.MonoType -> Bool -> Mono.MonoExpr
olmRebuild groups env members body memberType isTop =
    case members of
        [] ->
            body

        ( n, rhs, tOrig ) :: rest ->
            Mono.MonoLet
                (Mono.MonoDef n (Maybe.withDefault rhs (olmExpr groups env rhs)))
                (olmRebuild groups env rest body memberType False)
                (if isTop then
                    tOrig

                 else
                    memberType
                )


{-| Overlays a definition's right-hand side, or returns `Nothing` when it
does not change.
-}
olmDef : Dict.Dict String ( String, Mono.MonoType ) -> Dict.Dict String Mono.MonoType -> Mono.MonoDef -> Maybe Mono.MonoDef
olmDef groups env def =
    case def of
        Mono.MonoDef n rhs ->
            Maybe.map (Mono.MonoDef n) (olmExpr groups env rhs)

        Mono.MonoTailDef n params rhs ->
            Maybe.map (Mono.MonoTailDef n params) (olmExpr groups env rhs)


{-| Overlays each expression in a list, or returns `Nothing` when none
changes.
-}
olmList : Dict.Dict String ( String, Mono.MonoType ) -> Dict.Dict String Mono.MonoType -> List Mono.MonoExpr -> Maybe (List Mono.MonoExpr)
olmList groups env items =
    case items of
        [] ->
            Nothing

        x :: xs ->
            case ( olmExpr groups env x, olmList groups env xs ) of
                ( Nothing, Nothing ) ->
                    Nothing

                ( mx, mxs ) ->
                    Just (Maybe.withDefault x mx :: Maybe.withDefault xs mxs)


{-| Overlays the expression of each keyed pair, or returns `Nothing` when
none changes.
-}
olmNamed : Dict.Dict String ( String, Mono.MonoType ) -> Dict.Dict String Mono.MonoType -> List ( k, Mono.MonoExpr ) -> Maybe (List ( k, Mono.MonoExpr ))
olmNamed groups env items =
    case items of
        [] ->
            Nothing

        ( k, x ) :: xs ->
            case ( olmExpr groups env x, olmNamed groups env xs ) of
                ( Nothing, Nothing ) ->
                    Nothing

                ( mx, mxs ) ->
                    Just (( k, Maybe.withDefault x mx ) :: Maybe.withDefault xs mxs)


{-| Overlays the expression of each closure capture, or returns `Nothing`
when none changes.
-}
olmCaptures : Dict.Dict String ( String, Mono.MonoType ) -> Dict.Dict String Mono.MonoType -> List ( Name, Mono.MonoExpr, a ) -> Maybe (List ( Name, Mono.MonoExpr, a ))
olmCaptures groups env items =
    case items of
        [] ->
            Nothing

        ( n, x, t ) :: xs ->
            case ( olmExpr groups env x, olmCaptures groups env xs ) of
                ( Nothing, Nothing ) ->
                    Nothing

                ( mx, mxs ) ->
                    Just (( n, Maybe.withDefault x mx, t ) :: Maybe.withDefault xs mxs)


{-| Overlays the condition and value of each `if` branch, or returns
`Nothing` when none changes.
-}
olmBranches : Dict.Dict String ( String, Mono.MonoType ) -> Dict.Dict String Mono.MonoType -> List ( Mono.MonoExpr, Mono.MonoExpr ) -> Maybe (List ( Mono.MonoExpr, Mono.MonoExpr ))
olmBranches groups env items =
    case items of
        [] ->
            Nothing

        ( c, x ) :: xs ->
            case ( olmExpr groups env c, olmExpr groups env x, olmBranches groups env xs ) of
                ( Nothing, Nothing, Nothing ) ->
                    Nothing

                ( mc, mx, mxs ) ->
                    Just (( Maybe.withDefault c mc, Maybe.withDefault x mx ) :: Maybe.withDefault xs mxs)


{-| Overlays the inline leaves of a decision tree, or returns `Nothing` when
none changes. Jump leaves are reached through the case's jump list instead.
-}
olmDecider : Dict.Dict String ( String, Mono.MonoType ) -> Dict.Dict String Mono.MonoType -> Mono.Decider Mono.MonoChoice -> Maybe (Mono.Decider Mono.MonoChoice)
olmDecider groups env decider =
    case decider of
        Mono.Leaf (Mono.Inline e) ->
            Maybe.map (\e1 -> Mono.Leaf (Mono.Inline e1)) (olmExpr groups env e)

        Mono.Leaf (Mono.Jump _) ->
            Nothing

        Mono.Chain test success failure ->
            case ( olmDecider groups env success, olmDecider groups env failure ) of
                ( Nothing, Nothing ) ->
                    Nothing

                ( ms, mf ) ->
                    Just (Mono.Chain test (Maybe.withDefault success ms) (Maybe.withDefault failure mf))

        Mono.FanOut path edges fallback ->
            case ( olmNonemptyEdges groups env edges, olmDecider groups env fallback ) of
                ( Nothing, Nothing ) ->
                    Nothing

                ( me, mf ) ->
                    Just (Mono.FanOut path (Maybe.withDefault edges me) (Maybe.withDefault fallback mf))


{-| Overlays the decision trees of a fan-out's edges, or returns `Nothing`
when none changes.
-}
olmNonemptyEdges : Dict.Dict String ( String, Mono.MonoType ) -> Dict.Dict String Mono.MonoType -> NE.Nonempty ( a, Mono.Decider Mono.MonoChoice ) -> Maybe (NE.Nonempty ( a, Mono.Decider Mono.MonoChoice ))
olmNonemptyEdges groups env (NE.Nonempty ( test, d ) rest) =
    case ( olmDecider groups env d, olmEdges groups env rest ) of
        ( Nothing, Nothing ) ->
            Nothing

        ( md, mr ) ->
            Just (NE.Nonempty ( test, Maybe.withDefault d md ) (Maybe.withDefault rest mr))


{-| Overlays the decision trees of a list of fan-out edges, or returns
`Nothing` when none changes.
-}
olmEdges : Dict.Dict String ( String, Mono.MonoType ) -> Dict.Dict String Mono.MonoType -> List ( a, Mono.Decider Mono.MonoChoice ) -> Maybe (List ( a, Mono.Decider Mono.MonoChoice ))
olmEdges groups env edges =
    case edges of
        [] ->
            Nothing

        ( test, d ) :: rest ->
            case ( olmDecider groups env d, olmEdges groups env rest ) of
                ( Nothing, Nothing ) ->
                    Nothing

                ( md, mr ) ->
                    Just (( test, Maybe.withDefault d md ) :: Maybe.withDefault rest mr)


{-| Counts, under `lss.report`, the cost of one walk of
`flushLocalMultiEnrich`:

    e4a|walks       walks made
    e4a|nodes       nodes the walk visited
    e4a|oldVisits   nodes walking each group's body separately would visit
    e4a|groups      chains of instance definitions covered
    e4a|depth|<d>   walks whose deepest chain nesting is d
    e4a|item|<g>    oldVisits for a global, when at least 1,000,000

-}
enrichCensus : Dict.Dict String ( String, Mono.MonoType ) -> Dict.Dict String Mono.MonoType -> Mono.MonoExpr -> Engine.S -> Engine.S
enrichCensus groups rootEnv body s =
    if not s.env.lss.report then
        s

    else
        let
            ownGroup =
                if Dict.isEmpty rootEnv then
                    0

                else
                    1

            ( size, st ) =
                enrichCensusGo groups (1 + ownGroup) body { old = 0, groups = 0, maxDepth = 0 }

            old =
                st.old + ownGroup * size

            depth =
                max st.maxDepth ownGroup

            itemKey =
                case s.currentGlobal of
                    Just g ->
                        Mono.toComparableGlobal g

                    Nothing ->
                        "?"
        in
        s
            |> Engine.bumpArgFlowCensusBy "e4a|walks" 1
            |> Engine.bumpArgFlowCensusBy "e4a|nodes" size
            |> Engine.bumpArgFlowCensusBy "e4a|oldVisits" old
            |> Engine.bumpArgFlowCensusBy "e4a|groups" (st.groups + ownGroup)
            |> Engine.bumpArgFlowCensusBy ("e4a|depth|" ++ String.fromInt depth) 1
            |> (if old >= 1000000 then
                    Engine.bumpArgFlowCensusBy ("e4a|item|" ++ itemKey) old

                else
                    identity
               )


{-| What `enrichCensusGo` accumulates: the visits a separate walk per group
would make, the number of chains, and the deepest chain nesting.
-}
type alias EnrichCensus =
    { old : Int, groups : Int, maxDepth : Int }


{-| Returns the number of expression nodes in a subtree, and adds to the
census each chain inside it. `depth` is one more than the number of chains
enclosing the node.
-}
enrichCensusGo : Dict.Dict String ( String, Mono.MonoType ) -> Int -> Mono.MonoExpr -> EnrichCensus -> ( Int, EnrichCensus )
enrichCensusGo groups depth expr st =
    case olmChain groups expr of
        Just ( members, innerBody ) ->
            let
                ( rhsSize, st1 ) =
                    List.foldl
                        (\( _, rhs, _ ) ( n, a ) ->
                            let
                                ( m, a1 ) =
                                    enrichCensusGo groups depth rhs a
                            in
                            ( n + m, a1 )
                        )
                        ( 0, st )
                        members

                ( bodySize, st2 ) =
                    enrichCensusGo groups (depth + 1) innerBody st1
            in
            ( List.length members + rhsSize + bodySize
            , { st2 | old = st2.old + bodySize, groups = st2.groups + 1, maxDepth = max st2.maxDepth depth }
            )

        Nothing ->
            let
                ( childSum, st1 ) =
                    List.foldl
                        (\c ( n, a ) ->
                            let
                                ( m, a1 ) =
                                    enrichCensusGo groups depth c a
                            in
                            ( n + m, a1 )
                        )
                        ( 0, st )
                        (MonoTraverse.childrenOf expr)
            in
            ( 1 + childSum, st1 )


{-| Returns the definitions of a let-bound function's instances, each
translated at its type under the instance's position in recording order
(`retranslateAtInstance`). A function without instances gets one definition under its
own name, translated once in the item's store. A function that
nothing uses does not get here, since it is not in the typed graph.
-}
buildLocalDefs : Name -> TOpt.Expr TypeIds.MVarId -> Engine.NumberMultiEntry -> Step (List Mono.MonoDef)
buildLocalDefs name defBody entry s0 =
    if Mono.specMapIsEmpty entry.instances then
        case translate defBody s0 of
            ( e, s1 ) ->
                ( [ Mono.MonoDef name e ], s1 )

    else
        -- Instances iterate in recording order, the order their `$N` names were given in.
        Engine.traverse
            (\( ord, inst ) sx ->
                case retranslateAtInstance name ord defBody inst.monoType sx of
                    ( e, sx1 ) ->
                        ( Mono.MonoDef inst.freshName (MonoTraverse.renameLocal name inst.freshName e), sx1 )
            )
            (List.indexedMap Tuple.pair (Mono.specMapValues entry.instances))
            s0



-- ====== CASE / DECISION TREE ======


{-| Translates a case's decision tree: test paths are typed from the case
root (`specializeDtPath`), inline leaves are translated with their type
connected to the case's, and each branch is translated in its own scope.
-}
specializeDecider : Can.Type TypeIds.MVarId -> Name -> TOpt.Decider (TOpt.Choice TypeIds.MVarId) -> Step (Mono.Decider Mono.MonoChoice)
specializeDecider caseCanType root decider s0 =
    case decider of
        TOpt.Leaf choice ->
            case specializeChoice caseCanType choice s0 of
                ( mc, s1 ) ->
                    ( Mono.Leaf mc, s1 )

        TOpt.Chain testChain success failure ->
            case
                Engine.traverseNonempty
                    (\( path, test ) sx ->
                        case specializeDtPath root path sx of
                            ( mp, sx1 ) ->
                                ( ( mp, test ), sx1 )
                    )
                    testChain
                    s0
            of
                ( monoTestChain, s1 ) ->
                    case Engine.scoped (specializeDecider caseCanType root success) s1 of
                        ( monoSuccess, s2 ) ->
                            case Engine.scoped (specializeDecider caseCanType root failure) s2 of
                                ( monoFailure, s3 ) ->
                                    ( Mono.Chain monoTestChain monoSuccess monoFailure, s3 )

        TOpt.FanOut path edges fallback ->
            case specializeDtPath root path s0 of
                ( monoPath, s1 ) ->
                    case
                        Engine.traverseNonempty
                            (\( test, dec ) sx ->
                                case Engine.scoped (specializeDecider caseCanType root dec) sx of
                                    ( md, sx1 ) ->
                                        ( ( test, md ), sx1 )
                            )
                            edges
                            s1
                    of
                        ( monoEdges, s2 ) ->
                            case Engine.scoped (specializeDecider caseCanType root fallback) s2 of
                                ( monoFallback, s3 ) ->
                                    ( Mono.FanOut monoPath monoEdges monoFallback, s3 )


{-| Translates a decision-tree leaf: an inline expression is translated with
its type connected to the case's type; a jump is kept.
-}
specializeChoice : Can.Type TypeIds.MVarId -> TOpt.Choice TypeIds.MVarId -> Step Mono.MonoChoice
specializeChoice caseCanType choice s0 =
    case choice of
        TOpt.Inline expr ->
            case translate expr (connectTypes (TOpt.typeOf expr) caseCanType s0) of
                ( me, s1 ) ->
                    ( Mono.Inline me, s1 )

        TOpt.Jump index ->
            ( Mono.Jump index, s0 )


{-| Translates a case's shared branch bodies, each in its own scope with its
type connected to the case's type.
-}
specializeJumps : Can.Type TypeIds.MVarId -> List ( Int, TOpt.Expr TypeIds.MVarId ) -> Step (List ( Int, Mono.MonoExpr ))
specializeJumps caseCanType jumps s0 =
    Engine.traverse
        (\( idx, expr ) sx ->
            case Engine.scoped (\sy -> translate expr (connectTypes (TOpt.typeOf expr) caseCanType sy)) sx of
                ( me, sx1 ) ->
                    ( ( idx, me ), sx1 )
        )
        jumps
        s0


{-| Counts, under `lss.report`, how the lambda sets of a case's classified
type compare with those of each branch, position by position
(`caseanno|<classified>|<branch>`, labelled by `annoCellLabel`). A cell such
as `top|k1` is a position where a branch names one member and the classified
type has ⊤. Both the shared branch bodies and the decision tree's inline
leaves are compared.
-}
caseAnnoCensus : Mono.MonoType -> Mono.Decider Mono.MonoChoice -> List ( Int, Mono.MonoExpr ) -> Engine.S -> Engine.S
caseAnnoCensus classified decider jumps s =
    if not s.env.lss.report then
        s

    else
        deciderAnnoFold classified
            decider
            (List.foldl (\( _, e ) acc -> annoPairFold classified (Mono.typeOf e) acc) s jumps)


{-| Compares the classified type with each inline leaf of a decision tree,
for `caseAnnoCensus`.
-}
deciderAnnoFold : Mono.MonoType -> Mono.Decider Mono.MonoChoice -> Engine.S -> Engine.S
deciderAnnoFold classified decider s =
    case decider of
        Mono.Leaf (Mono.Inline e) ->
            annoPairFold classified (Mono.typeOf e) s

        Mono.Leaf (Mono.Jump _) ->
            s

        Mono.Chain _ yes no ->
            deciderAnnoFold classified no (deciderAnnoFold classified yes s)

        Mono.FanOut _ edges def ->
            List.foldl (\( _, d ) acc -> deciderAnnoFold classified d acc)
                (deciderAnnoFold classified def s)
                (NE.toList edges)


{-| Compares two types' lambda sets position by position under the
`caseanno` prefix.
-}
annoPairFold : Mono.MonoType -> Mono.MonoType -> Engine.S -> Engine.S
annoPairFold =
    annoPairFoldWith "caseanno"


{-| Counts, under `prefix`, one census cell for each pair of lambda sets at
the same position of two types, walking functions, lists, tuples, records and
custom types where their shapes agree and skipping where they do not.
-}
annoPairFoldWith : String -> Mono.MonoType -> Mono.MonoType -> Engine.S -> Engine.S
annoPairFoldWith prefix a b s =
    case ( a, b ) of
        ( Mono.MFunction annoA argsA retA, Mono.MFunction annoB argsB retB ) ->
            if List.length argsA == List.length argsB then
                List.foldl (\( x, y ) acc -> annoPairFoldWith prefix (Hash.value x) (Hash.value y) acc)
                    (annoPairFoldWith prefix (Hash.value retA) (Hash.value retB) (bumpAnnoCell prefix annoA annoB s))
                    (List.map2 Tuple.pair argsA argsB)

            else
                s

        ( Mono.MList xa, Mono.MList xb ) ->
            annoPairFoldWith prefix (Hash.value xa) (Hash.value xb) s

        ( Mono.MTuple xsa, Mono.MTuple xsb ) ->
            if Mono.tupleArity xsa == Mono.tupleArity xsb then
                List.foldl (\( x, y ) acc -> annoPairFoldWith prefix (Hash.value x) (Hash.value y) acc) s (List.map2 Tuple.pair (Mono.tupleToList xsa) (Mono.tupleToList xsb))

            else
                s

        ( Mono.MRecord fa, Mono.MRecord fb ) ->
            Dict.foldl
                (\k va acc ->
                    case Dict.get k fb of
                        Just vb ->
                            annoPairFoldWith prefix (Hash.value va) (Hash.value vb) acc

                        Nothing ->
                            acc
                )
                s
                fa

        ( Mono.MCustom _ _ xsa, Mono.MCustom _ _ xsb ) ->
            if List.length xsa == List.length xsb then
                List.foldl (\( x, y ) acc -> annoPairFoldWith prefix (Hash.value x) (Hash.value y) acc) s (List.map2 Tuple.pair xsa xsb)

            else
                s

        _ ->
            s


{-| Counts one census cell named by `prefix` and the labels of two
annotations.
-}
bumpAnnoCell : String -> Mono.LambdaSetAnno -> Mono.LambdaSetAnno -> Engine.S -> Engine.S
bumpAnnoCell prefix a b s =
    Engine.bumpArgFlowCensus (prefix ++ "|" ++ annoCellLabel a ++ "|" ++ annoCellLabel b) s


{-| Counts, under `lss.report`, how a destructor's classified type compares
with the type projected from its root's bound type, position by position
(`destranno|<classified>|<projected>`).
-}
destrAnnoCensus : Mono.MonoType -> Mono.MonoType -> Engine.S -> Engine.S
destrAnnoCensus classified projected s =
    if not s.env.lss.report then
        s

    else
        annoPairFoldWith "destranno" classified projected s


{-| Counts, under `lss.report` and when the classified type has a ⊤, how a
destructor that reads a constructor field compares with the union of that
field's type over every spec of the constructor created so far
(`destrBnow|<classified>|<union>`), or that there are none.
-}
destrBNowCensus : Mono.MonoType -> Mono.MonoPath -> Engine.S -> Engine.S
destrBNowCensus classified monoPath s =
    if not (s.env.lss.report && Mono.hasTopAnno classified) then
        s

    else
        case monoPath of
            Mono.MonoIndex fieldIx (Mono.CustomContainer ctorName) _ subPath ->
                case Mono.getMonoPathType subPath of
                    Mono.MCustom ctorHome _ _ ->
                        case ctorFieldUnion ctorHome ctorName fieldIx s of
                            Just unionT ->
                                annoPairFoldWith "destrBnow" classified unionT s

                            Nothing ->
                                Engine.bumpArgFlowCensus "destrBnow|noEntries" s

                    _ ->
                        s

            _ ->
                s


{-| Returns field `fieldIx`'s type combined over every spec of the
constructor, by `Mono.enrichAnnotations`, or `Nothing` when there is none.
Each spec's type is read as curried, so the field is the first parameter
after `fieldIx` stages.
-}
ctorFieldUnion : ModuleName.Canonical -> Name -> Int -> Engine.S -> Maybe Mono.MonoType
ctorFieldUnion ctorHome ctorName fieldIx s =
    let
        global =
            Mono.Global ctorHome ctorName
    in
    List.foldl
        (\specId acc ->
            case Array.get specId s.registry.reverseMapping of
                Just (Just ( _, t )) ->
                    case ctorFieldAt fieldIx t of
                        Just ft ->
                            case acc of
                                Just u ->
                                    Just (Mono.enrichAnnotations u ft)

                                Nothing ->
                                    Just ft

                        Nothing ->
                            acc

                _ ->
                    acc
        )
        Nothing
        (Engine.specIdsForGlobal global s)


{-| Returns the first parameter type of stage `i` of a function type.
-}
ctorFieldAt : Int -> Mono.MonoType -> Maybe Mono.MonoType
ctorFieldAt i t =
    case t of
        Mono.MFunction _ (a :: _) r ->
            if i <= 0 then
                Just (Hash.value a)

            else
                ctorFieldAt (i - 1) (Hash.value r)

        _ ->
            Nothing


{-| Returns the census label for an annotation: `k1` for a one-member set,
`kN` for any other set, `var`, `top` or `part`.
-}
annoCellLabel : Mono.LambdaSetAnno -> String
annoCellLabel anno =
    case anno of
        Mono.LSet [ _ ] ->
            "k1"

        Mono.LSet _ ->
            "kN"

        Mono.LVar _ ->
            "var"

        Mono.LTop _ ->
            "top"

        Mono.LPartial _ ->
            "part"


{-| Returns a case's type for when its classified type has type variables:
the structure of the first branch (the shared bodies first, then the decision
tree's inline leaves), with lambda sets joined over every branch
(`joinBranchTypes`). With no branch it returns `fallback`.

Taking the first branch's sets alone would be wrong: one branch's one-member
set would stand for the whole case even when another branch's set is unknown,
and a call through it could then be bound to the wrong function.

-}
inferCaseType : List ( Int, Mono.MonoExpr ) -> Mono.Decider Mono.MonoChoice -> Mono.MonoType -> Mono.MonoType
inferCaseType jumps decider fallback =
    case List.map (\( _, e ) -> Mono.typeOf e) jumps ++ deciderLeafTypes decider of
        first :: rest ->
            List.foldl (\t acc -> joinBranchTypes acc t) first rest

        [] ->
            fallback


{-| Returns the type of every inline leaf of a decision tree, success before
failure and edges before the fallback.
-}
deciderLeafTypes : Mono.Decider Mono.MonoChoice -> List Mono.MonoType
deciderLeafTypes decider =
    case decider of
        Mono.Leaf (Mono.Inline e) ->
            [ Mono.typeOf e ]

        Mono.Leaf (Mono.Jump _) ->
            []

        Mono.Chain _ yes no ->
            deciderLeafTypes yes ++ deciderLeafTypes no

        Mono.FanOut _ edges def ->
            List.concatMap (\( _, d ) -> deciderLeafTypes d) (NE.toList edges) ++ deciderLeafTypes def


{-| Returns `acc` with each lambda set joined, position by position, with the
one at the same position of `next`. Where the two shapes disagree, `acc` is
kept from that point down.

A position where either side is an `LSet` or `LPartial` is joined by
`Mono.unionAnno`. Where both are a set variable or ⊤, `acc`'s annotation is
kept: two set variables from separate read-backs are numbered independently,
and joining them would give ⊤ for no reason.

-}
joinBranchTypes : Mono.MonoType -> Mono.MonoType -> Mono.MonoType
joinBranchTypes acc next =
    case ( acc, next ) of
        ( Mono.MFunction annoA argsA retA, Mono.MFunction annoB argsB retB ) ->
            if List.length argsA == List.length argsB then
                Mono.mFunction (joinBranchAnno annoA annoB) (List.map2 joinBranchChildren argsA argsB) (joinBranchChildren retA retB)

            else
                acc

        ( Mono.MList xa, Mono.MList xb ) ->
            Mono.mList (joinBranchChildren xa xb)

        ( Mono.MTuple xsa, Mono.MTuple xsb ) ->
            case Mono.tupleMap2 joinBranchChildren xsa xsb of
                Just xs ->
                    Mono.mTuple xs

                Nothing ->
                    acc

        ( Mono.MRecord fieldsA, Mono.MRecord fieldsB ) ->
            if Dict.keys fieldsA == Dict.keys fieldsB then
                Mono.mRecord (Dict.map (\k ta -> joinBranchChildren ta (Maybe.withDefault ta (Dict.get k fieldsB))) fieldsA)

            else
                acc

        ( Mono.MCustom homeA nameA argsA, Mono.MCustom homeB nameB argsB ) ->
            if homeA == homeB && nameA == nameB && List.length argsA == List.length argsB then
                Mono.mCustom homeA nameA (List.map2 joinBranchChildren argsA argsB)

            else
                acc

        _ ->
            acc


{-| Does what `joinBranchTypes` does for two child types.
-}
joinBranchChildren : Hashed Mono.MonoType -> Hashed Mono.MonoType -> Mono.MonoType
joinBranchChildren acc next =
    joinBranchTypes (Hash.value acc) (Hash.value next)


{-| Joins two annotations as `joinBranchTypes` describes for one position.
-}
joinBranchAnno : Mono.LambdaSetAnno -> Mono.LambdaSetAnno -> Mono.LambdaSetAnno
joinBranchAnno acc next =
    case ( acc, next ) of
        ( Mono.LSet _, _ ) ->
            Mono.unionAnno acc next

        ( _, Mono.LSet _ ) ->
            Mono.unionAnno acc next

        ( Mono.LPartial _, _ ) ->
            Mono.unionAnno acc next

        ( _, Mono.LPartial _ ) ->
            Mono.unionAnno acc next

        _ ->
            acc


{-| Translates a decision-tree test path, typing each step from the type the
variable environment binds to the case root. Aborts the build when the root is
unbound.
-}
specializeDtPath : Name -> TypedPath.Path -> Step Mono.MonoDtPath
specializeDtPath root path s0 =
    case path of
        TypedPath.Empty ->
            case Engine.lookupVar root s0 of
                ( Just t, s1 ) ->
                    ( Mono.DtRoot root t, s1 )

                ( Nothing, s1 ) ->
                    ( Engine.crashFailure (EngineBug ("case root not in varEnv: " ++ root)), s1 )

        TypedPath.Index index hint subPath ->
            case specializeDtPath root subPath s0 of
                ( monoSubPath, s1 ) ->
                    let
                        i =
                            Index.toMachine index
                    in
                    case projIndexType (dtHintToProj hint) i (Mono.dtPathType monoSubPath) s1 of
                        ( resultType, s2 ) ->
                            ( Mono.DtIndex i (dtHintToKind hint) resultType monoSubPath, s2 )

        TypedPath.Unbox subPath ->
            case specializeDtPath root subPath s0 of
                ( monoSubPath, s1 ) ->
                    case computeUnboxResultType (Mono.dtPathType monoSubPath) s1 of
                        ( resultType, s2 ) ->
                            ( Mono.DtUnbox resultType monoSubPath, s2 )



-- ====== DESTRUCTURE ======


{-| Translates a destructor: its path is typed from the root's bound type
(`specializePath`) and its type is classified.

With LSS on and a ⊤ in the classified type, the classified type is enriched
with the lambda sets of the type projected down the path from the root
(`Mono.enrichAnnotations`), which can carry sets that came in through the
root's type arguments. Sets carried only by a constructor's declared field
types are not recovered here; reading the constructor's specs now could miss
constructions not yet translated.

-}
specializeDestructor : TOpt.Destructor TypeIds.MVarId -> Step Mono.MonoDestructor
specializeDestructor (TOpt.Destructor name path meta) s0 =
    case specializePath path s0 of
        ( monoPath, sP ) ->
            case classifyAs Mono.tkClassDestr meta.tipe sP of
                ( monoType0, sD ) ->
                    let
                        monoType =
                            if not (sD.env.lss.enabled && Mono.hasTopAnno monoType0) then
                                monoType0

                            else
                                Mono.enrichAnnotations monoType0 (Mono.getMonoPathType monoPath)

                        sD1 =
                            destrBNowCensus monoType0
                                monoPath
                                (destrAnnoCensus monoType0 (Mono.getMonoPathType monoPath) sD)
                    in
                    ( Mono.MonoDestructor name monoPath monoType, sD1 )


{-| Translates a destructor path, typing each step from the type the
variable environment binds to the root. Aborts the build when the root is
unbound or a step does not fit its container's type.
-}
specializePath : TOpt.Path -> Step Mono.MonoPath
specializePath path s0 =
    case path of
        TOpt.Root name ->
            case Engine.lookupVar name s0 of
                ( Just t, s1 ) ->
                    ( Mono.MonoRoot name t, s1 )

                ( Nothing, s1 ) ->
                    ( Engine.crashFailure (EngineBug ("destruct root not in varEnv: " ++ name)), s1 )

        TOpt.Index index hint subPath ->
            case specializePath subPath s0 of
                ( monoSubPath, s1 ) ->
                    let
                        i =
                            Index.toMachine index
                    in
                    case projIndexType (hintToProj hint) i (Mono.getMonoPathType monoSubPath) s1 of
                        ( resultType, s2 ) ->
                            ( Mono.MonoIndex i (hintToKind hint) resultType monoSubPath, s2 )

        TOpt.Field fieldName subPath ->
            case specializePath subPath s0 of
                ( monoSubPath, s1 ) ->
                    case Mono.getMonoPathType monoSubPath of
                        Mono.MRecord fields ->
                            case Dict.get fieldName fields of
                                Just t ->
                                    ( Mono.MonoField fieldName (Hash.value t) monoSubPath, s1 )

                                Nothing ->
                                    ( Engine.crashFailure (EngineBug ("field not in record: " ++ fieldName)), s1 )

                        _ ->
                            ( Engine.crashFailure (EngineBug "field projection: container not Mono.mRecord"), s1 )

        TOpt.Unbox subPath ->
            case specializePath subPath s0 of
                ( monoSubPath, s1 ) ->
                    case computeUnboxResultType (Mono.getMonoPathType monoSubPath) s1 of
                        ( resultType, s2 ) ->
                            ( Mono.MonoUnbox resultType monoSubPath, s2 )



-- ====== PROJECTION-TYPE COMPUTATION ======


{-| The kind of container one indexed path step reads from: a list, a tuple,
or the named constructor of a custom type.
-}
type ProjKind
    = PList
    | PTuple
    | PCustom Name


{-| Returns the type at `index` of a container. For a list, index 0 is the
head, whose type is the element type, and any other index is the tail, whose
type is the list's. Aborts the build when the container does not match `kind`.
-}
projIndexType : ProjKind -> Int -> Mono.MonoType -> Step Mono.MonoType
projIndexType kind index container s0 =
    case kind of
        PList ->
            case container of
                Mono.MList elem ->
                    if index == 0 then
                        ( Hash.value elem, s0 )

                    else
                        ( container, s0 )

                _ ->
                    ( Engine.crashFailure (EngineBug "list projection: container not Mono.mList"), s0 )

        PTuple ->
            case container of
                Mono.MTuple elems ->
                    case List.head (List.drop index (Mono.tupleToList elems)) of
                        Just t ->
                            ( Hash.value t, s0 )

                        Nothing ->
                            ( Engine.crashFailure (EngineBug "tuple projection: index out of range"), s0 )

                _ ->
                    ( Engine.crashFailure (EngineBug "tuple projection: container not Mono.mTuple"), s0 )

        PCustom ctorName ->
            computeCustomFieldType ctorName index container s0


{-| Returns the type of field `index` of constructor `ctorName`, with the
custom type's arguments substituted for its parameters. Aborts the build when
the container is not a custom type, or the type or field is not found.
-}
computeCustomFieldType : Name -> Int -> Mono.MonoType -> Step Mono.MonoType
computeCustomFieldType ctorName index container s0 =
    case container of
        Mono.MCustom home typeName typeArgs ->
            case Engine.unionOf home typeName s0 of
                ( Just (Can.Union unionData), s1 ) ->
                    case findCtorArg ctorName index unionData.alts of
                        Just canArgType ->
                            instantiateUnionType unionData.vars (List.map Hash.value typeArgs) canArgType s1

                        Nothing ->
                            ( Engine.crashFailure (EngineBug ("ctor field not found: " ++ ctorName ++ "@" ++ String.fromInt index)), s1 )

                ( Nothing, s1 ) ->
                    ( Engine.crashFailure (EngineBug ("union not found: " ++ typeName)), s1 )

        _ ->
            ( Engine.crashFailure (EngineBug "custom field projection: container not Mono.mCustom"), s0 )


{-| Returns the type of the single field of a custom type with one
constructor of one field, with the type's arguments substituted. Aborts the
build for any other type.
-}
computeUnboxResultType : Mono.MonoType -> Step Mono.MonoType
computeUnboxResultType container s0 =
    case container of
        Mono.MCustom home typeName typeArgs ->
            case Engine.unionOf home typeName s0 of
                ( Just (Can.Union unionData), s1 ) ->
                    case unionData.alts of
                        [ Can.Ctor c ] ->
                            case c.args of
                                [ canArgType ] ->
                                    instantiateUnionType unionData.vars (List.map Hash.value typeArgs) canArgType s1

                                _ ->
                                    ( Engine.crashFailure (EngineBug "unbox: constructor is not single-arg"), s0 )

                        _ ->
                            ( Engine.crashFailure (EngineBug "unbox: type is not single-constructor"), s0 )

                ( Nothing, s1 ) ->
                    ( Engine.crashFailure (EngineBug ("unbox: union not found: " ++ typeName)), s1 )

        _ ->
            ( Engine.crashFailure (EngineBug "unbox: container not Mono.mCustom"), s0 )


{-| Returns the declared type of field `index` of the constructor named
`ctorName`.
-}
findCtorArg : Name -> Int -> List Can.Ctor -> Maybe (Can.Type Name)
findCtorArg ctorName index alts =
    case List.filter (\(Can.Ctor c) -> c.name == ctorName) alts of
        (Can.Ctor c) :: _ ->
            List.head (List.drop index c.args)

        [] ->
            Nothing


{-| Returns a constructor field's declared type with the custom type's
parameters, `vars`, replaced by the container's type arguments. Each parameter
gets a new variable id, and the type is converted with those ids bound to the
arguments.
-}
instantiateUnionType : List Name -> List Mono.MonoType -> Can.Type Name -> Step Mono.MonoType
instantiateUnionType vars typeArgs canArgType s0 =
    case allocFreshIds (List.length vars) s0 of
        ( ids, s1 ) ->
            let
                nameToId =
                    Dict.fromList (List.map2 Tuple.pair vars ids)

                subst =
                    Dict.fromList (List.map2 (\id t -> ( Id.toComparable id, t )) ids typeArgs)

                convertedArg =
                    Analysis.convertCanTypeNameToMVarId nameToId canArgType

                ( mt, intern1 ) =
                    Zonk.canTypeToMonoWithI subst convertedArg s1.intern
            in
            ( mt, { s1 | intern = intern1 } )


{-| Returns `n` new type variable ids.
-}
allocFreshIds : Int -> Step (List TypeIds.MVarId)
allocFreshIds n s0 =
    Engine.traverse (\_ -> allocFreshId) (List.repeat n ()) s0


{-| Returns a new type variable id from the engine's counter.
-}
allocFreshId : Step TypeIds.MVarId
allocFreshId =
    \s -> ( s.nextMVarId, { s | nextMVarId = Id.succ s.nextMVarId } )


{-| Returns the container kind a destructor path step's hint names.
-}
hintToKind : TOpt.ContainerHint -> Mono.ContainerKind
hintToKind hint =
    case hint of
        TOpt.HintList ->
            Mono.ListContainer

        TOpt.HintTuple2 ->
            Mono.Tuple2Container

        TOpt.HintTuple3 ->
            Mono.Tuple3Container

        TOpt.HintCustom name ->
            Mono.CustomContainer name


{-| Returns the projection a destructor path step's hint calls for.
-}
hintToProj : TOpt.ContainerHint -> ProjKind
hintToProj hint =
    case hint of
        TOpt.HintList ->
            PList

        TOpt.HintTuple2 ->
            PTuple

        TOpt.HintTuple3 ->
            PTuple

        TOpt.HintCustom name ->
            PCustom name


{-| Returns the container kind a decision-tree path step's hint names.
-}
dtHintToKind : TypedPath.ContainerHint -> Mono.ContainerKind
dtHintToKind hint =
    case hint of
        TypedPath.HintList ->
            Mono.ListContainer

        TypedPath.HintTuple2 ->
            Mono.Tuple2Container

        TypedPath.HintTuple3 ->
            Mono.Tuple3Container

        TypedPath.HintCustom name ->
            Mono.CustomContainer name


{-| Returns the projection a decision-tree path step's hint calls for.
-}
dtHintToProj : TypedPath.ContainerHint -> ProjKind
dtHintToProj hint =
    case hint of
        TypedPath.HintList ->
            PList

        TypedPath.HintTuple2 ->
            PTuple

        TypedPath.HintTuple3 ->
            PTuple

        TypedPath.HintCustom name ->
            PCustom name



-- ====== HELPERS ======


{-| Returns a global's type annotation, if the environment has one.
-}
lookupAnnotation : TOpt.Global -> Step (Maybe (Can.Annotation TypeIds.MVarId))
lookupAnnotation global s =
    ( Engine.annotationOf global s.env, s )


{-| Converts a TypedOptimized global name to a monomorphized one.
-}
toptToMonoGlobal : TOpt.Global -> Mono.Global
toptToMonoGlobal (TOpt.Global home name) =
    Mono.Global home name


{-| Returns `abiType`, the type a kernel used as a function value gets, after
checking that it agrees with the use. An argument or result that is an `Int`,
`Float` or `Char` at the use (`useCanType`) must be the same one in `abiType`
(`KernelAbi.keepsUsePrimitives`); otherwise this crashes, naming the kernel.
`Compiler.PreMono.TypedKernelValues` is the pass meant to turn such a reference
into a lambda around a saturated call before it gets here.

The body of a kernel alias (`succeed = Elm.Kernel.Json.succeed`) is exempt. The
state the use type is read with is discarded, so the check changes nothing.

-}
checkKernelValueAbi : String -> String -> Mono.MonoType -> Can.Type TypeIds.MVarId -> Engine.S -> Mono.MonoType
checkKernelValueAbi home name abiType useCanType s =
    let
        inAliasBody =
            case s.currentGlobal of
                Just (Mono.Global gHome gName) ->
                    LssInfer.kernelAliasOf (TOpt.Global gHome gName) s /= Nothing

                _ ->
                    False
    in
    if inAliasBody then
        abiType

    else
        case classifyAs Mono.tkClassMisc useCanType s of
            ( useType, _ ) ->
                if KernelAbi.keepsUsePrimitives abiType useType then
                    abiType

                else
                    System.Crash.crash
                        ("REP_CLOSURE_003: kernel "
                            ++ home
                            ++ "."
                            ++ name
                            ++ " used as a function value at a type whose Int, Float or Char arguments or result its ABI boxes; "
                            ++ "Compiler.PreMono.TypedKernelValues should have made it a lambda"
                        )
