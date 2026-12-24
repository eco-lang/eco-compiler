module Compiler.GenerateMlir.Context exposing
    ( Context, FuncSignature, PendingLambda, TypeRegistry, VarInfo
    , initContext, withInlineBodies, withLambdaSymbols, withEcoConfig, withCtorBySpec, withListTemplates, withEntryMain
    , freshVar, freshOpId, lookupVar, addVarMapping, addDecoderExpr, ctxForSiblingRegion, ctxAfterBranchOp
    , getOrCreateTypeIdForMonoType, collectUsedTypes, usedTypes, typeInfosResolved, typeDescsOn, typeDescSymbolOf, typeIdAttr, registerKernelCall
    , buildSignatures, signatureOf, kernelFuncSignatureFromType
    , KernelDeclInfo
    , registerKernelInstance
    , PsplitInfo, SlotPlan, SplitParamInfo, SplitSpec(..), SretInfo, freshSlotVars, residualResultType, closureResultType, Arity0Ref(..), withArity0BySpec, withCtorCensus, withReprInfo, printShapesOf, nullableInfo, nullableOfPrintType, taggedOfPrintType, tagFormOf, isTagged, withPsplitPromoted, withSretPromoted, withHashedPromoted
    )

{-| MLIR code generation is a pure fold over each function's expression
tree, so every piece of state it needs travels in one record, the `Context`,
threaded through every generator. This module defines that record and the
operations that read and update it.

The state falls into four kinds.

  - Counters. `freshVar` and `freshOpId` hand out the next SSA variable name
    (`%N`) and operation id (`opN`) from a counter.
  - Lexical scope. `varMappings` maps an Elm name to the SSA variable that
    holds its value and that variable's MLIR type. MLIR regions scope SSA
    values: a value defined in one alternative of a branch is not visible in
    a sibling alternative, nor after the branch op. `ctxForSiblingRegion` and
    `ctxAfterBranchOp` carry the counters and accumulators forward across a
    branch while putting the scope back.
  - Accumulators. Lambdas and functions to emit later, the kernel
    declarations the module will need, the eco/system effect managers
    reached, and the debug type graph, all collected as code is generated.
  - Tables installed once at codegen entry and only read afterwards: the
    function signatures, the inlinable bodies, the constructor shapes, the
    three constant maps, the `$sret` and `$psplit` promotions, the project
    configuration and the `List.map` templates. The signature table is
    passed to `initContext`; the others start empty (or at their default)
    and a `with*` function installs each.

A _signature table_ is an `Array` indexed by SpecId, holding the parameter and
result types of each callable node; `buildSignatures` makes it.

A _kernel declaration_ is the `func.func private` that the emitted module
needs for every kernel symbol it calls. Each symbol has exactly one ABI: a
second registration with different argument or result types crashes the
compile.

The debug type graph gives every `MonoType` printed by `eco.dbg` a numeric
TypeId; `getOrCreateTypeIdForMonoType` registers the types reached from a
type before the type itself. With `names.typeDescs` on, the TypeId is only a
handle inside code generation: what the output names a type by is its
descriptor symbol (`typeDescSymbolOf`, `typeIdAttr`).


# Types

@docs Context, FuncSignature, PendingLambda, TypeRegistry, VarInfo


# Building a context

@docs initContext, withInlineBodies, withLambdaSymbols, withEcoConfig, withCtorBySpec, withListTemplates, withEntryMain


# Names and scope

@docs freshVar, freshOpId, lookupVar, addVarMapping, addDecoderExpr, ctxForSiblingRegion, ctxAfterBranchOp


# Type graph and kernel calls

@docs getOrCreateTypeIdForMonoType, collectUsedTypes, usedTypes, typeDescsOn, typeDescSymbolOf, typeIdAttr, registerKernelCall


# Signatures

@docs buildSignatures, signatureOf, kernelFuncSignatureFromType


# Kernel declarations

@docs KernelDeclInfo


# Kernel instances

@docs registerKernelInstance


# Promotions and constant tables

@docs PsplitInfo, SlotPlan, SplitParamInfo, SplitSpec, SretInfo, freshSlotVars, residualResultType, closureResultType, Arity0Ref, withArity0BySpec, withCtorCensus, withReprInfo, printShapesOf, nullableInfo, nullableOfPrintType, taggedOfPrintType, tagFormOf, isTagged, withPsplitPromoted, withSretPromoted

-}

import Array exposing (Array)
import Bitwise
import Compiler.Config as Config
import Compiler.GenerateMlir.CtorCensus as CtorCensus
import Compiler.GenerateMlir.HashedSpine as HashedSpine
import Compiler.Core.Name as Name
import Compiler.GenerateMlir.KernelAbi as KernelAbi
import Compiler.GenerateMlir.Types as Types
import Compiler.IR.Kernel.Facts as KernelFacts
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.MonoOpt.EraseWrappers as EraseWrappers
import Compiler.MonoOpt.ListTemplate as ListTemplate
import Dict
import Hash
import Kv exposing (Kv)
import Mlir.Mlir exposing (MlirAttr(..), MlirOp, MlirType)
import Set
import System.Crash exposing (crash)



-- ====== CONTEXT ======


{-| The parameter and result types of one callable node, as code generation
sees it.

`returnType` is what a call that supplies all of `paramTypes` returns, which
for a staged definition is itself a function type (see `residualResultType`).
A definition or port whose body is not a closure or tail-recursive
function, an enum, and an extern or effect-manager leaf whose type is not a
function, has no parameters. `evaluatorBoxesAll` is `True`
only for externs and effect-manager leaves, whose closure evaluator takes
every parameter as `!eco.value`.

-}
type alias FuncSignature =
    { paramTypes : List Mono.MonoType
    , returnType : Mono.MonoType
    , evaluatorBoxesAll : Bool
    }


{-| A tuple or constructor value held as one SSA variable per field rather
than as one boxed value, a _scalar-split_ value.

`slots` are the SSA variables holding the fields in layout order, each with
its MLIR type: an unboxed primitive or an `!eco.value`, as the layout stores
that field. `split` says how the fields map back onto the boxed value.

-}
type alias SplitParamInfo =
    { slots : List ( String, MlirType )
    , split : SplitSpec
    }


{-| How a boxed value is split into scalar slots.

`SplitTuple` splits a tuple and `SplitCtor` a constructor; each carries the
layout that places the fields.

-}
type SplitSpec
    = SplitTuple Types.TupleLayout
    | SplitCtor Types.CtorLayout


{-| The result promotion of one function that has a `$sret` worker: a
version of the function that returns each field of its tuple result as a
separate result instead of one boxed tuple.

`slotTypes` are the MLIR types of those results, in the order of `layout`.

`ctor` is `Just` the constructor when the result is a custom type with one
constructor of two or three fields (plans/constructor-representation-levels.md
S1): its fields are then laid out and returned as a tuple's, a result leaf is a
call of that constructor, and the shim rebuilds the custom value.

-}
type alias SretInfo =
    { layout : Types.TupleLayout
    , slotTypes : Mono.TupleShape MlirType
    , ctor : Maybe Mono.CtorShape
    }


{-| What a reference to an arity-0 spec emits in place of a call.

`NullWordRef` is the null word of the nullary constructor of a nullable type
(HEAP_085); `NullConsRef` the tag of a nullary constructor or enum that is a
null-cons constant; `ConstCtorRef` marks a nullary constructor that is a
well-known constant (`Nothing`); `ConstThunkRef` carries the body of a
constant thunk. A spec that several apply to gets the first in that order.

-}
type Arity0Ref
    = NullWordRef Mono.NullWord
    | NullConsRef Int
    | ConstCtorRef
    | ConstThunkRef Mono.MonoExpr


{-| Gives each slot type a fresh SSA variable, in order, and returns the
variables with their types.
-}
freshSlotVars : Context -> Mono.TupleShape MlirType -> ( Mono.TupleShape ( String, MlirType ), Context )
freshSlotVars ctx slots =
    Mono.tupleMapAccum
        (\ty c ->
            let
                ( v, c1 ) =
                    freshVar c
            in
            ( ( v, ty ), c1 )
        )
        ctx
        slots


{-| Returns the context with the `$sret` result promotions installed, keyed
by SpecId.
-}
withSretPromoted : Kv Int SretInfo -> Context -> Context
withSretPromoted d ctx =
    { ctx | sretPromoted = d }


{-| Returns the context with the `$hashed` workers installed: for each SpecId
that has one, the `Hash.hashed` template its result leaves are hashed with
(`Compiler.GenerateMlir.HashedSpine.promote`).
-}
withHashedPromoted : Kv Int HashedSpine.Template -> Context -> Context
withHashedPromoted d ctx =
    { ctx | hashedPromoted = d }


{-| The parameter promotion of one function that has a `$psplit` worker: a
version of the function that takes some boxed parameters as their fields.

`paramPlans` has one entry per parameter of the original function, in order;
`Nothing` means that parameter is passed as it is.

-}
type alias PsplitInfo =
    { paramPlans : List (Maybe SlotPlan)
    }


{-| The plan for one promoted parameter of a `$psplit` worker: how the boxed
value is split, and the MLIR type of each slot it becomes.
-}
type alias SlotPlan =
    { spec : SplitSpec
    , slotTypes : List MlirType
    }


{-| Returns the context with the `$psplit` parameter promotions installed,
keyed by SpecId.
-}
withPsplitPromoted : Dict.Dict Int PsplitInfo -> Context -> Context
withPsplitPromoted d ctx =
    { ctx | psplitPromoted = d }


{-| Returns the signature of a kernel function of type `funcType`: every
arrow flattened into one parameter list, and the final result type.
-}
kernelFuncSignatureFromType : Mono.MonoType -> FuncSignature
kernelFuncSignatureFromType funcType =
    let
        ( argTypes, retType ) =
            Mono.decomposeFunctionType funcType
    in
    { paramTypes = argTypes
    , returnType = retType
    , evaluatorBoxesAll = False
    }


{-| The SSA variable that holds a name's value, and that variable's MLIR
type.
-}
type alias VarInfo =
    { ssaVar : String
    , mlirType : MlirType
    }


{-| The state threaded through code generation; the module docstring
describes its four kinds of field.

Several fields mean more than their names say. `signatures` is the signature
table. `currentLetSiblings` maps the names bound by the let chain being
generated to their placeholder SSA variables, so that its bindings can refer
to one another. `fwdRefdLetNames` holds the names of that chain referred to
by an earlier binding of it; it is computed only when the chain holds a tuple
or constructor that could be promoted, and is empty otherwise.
`tailRecLetBody` is the real loop body while the lets of a tail-recursive
step are generated, and `Nothing` otherwise. `splitAggParams` holds the
scalar-split values in scope, by name: tail-loop parameters, `$psplit`
worker parameters and promoted let bindings. `sretTailLayout` is set only
while the result of a `$sret` worker's body is generated.

`arity0BySpec` lets a reference to an arity-0 spec emit its constant value,
or a constant thunk's body, in place of a call; the spec's own function is
still emitted. It holds one `Arity0Ref` per such spec (see there for which one
a spec gets when several apply).

`listTemplates` holds the elm/core `List` specs compiled as one `eco.list.*`
template op (`Compiler.MonoOpt.ListTemplate`); it is empty when `list.chunks`
is off.

`entryMainSpec` is the SpecId of the program's `main` (`MonoGraph`'s
`StaticMain`), the one global whose node is generated as the entry; a `main`
of any other module is an ordinary top-level value.

-}
type alias Context =
    { nextVar : Int
    , nextOpId : Int
    , registry : Mono.SpecializationRegistry
    , pendingLambdas : List PendingLambda
    , pendingFuncOps : List MlirOp
    , signatures : Array (Maybe FuncSignature)
    , varMappings : Dict.Dict String VarInfo
    , currentLetSiblings : Dict.Dict String VarInfo
    , kernelDecls : Dict.Dict String KernelDeclInfo -- by symbol name
    , ecoSystemManagers : Set.Set String -- home modules of the eco/system effect-manager leaves reached
    , typeRegistry : TypeRegistry
    , decoderExprs : Dict.Dict String Mono.MonoExpr -- let-bound expressions, by name, for decoder fusion
    , currentFuncName : String -- for crash messages, and the enclosing symbol of stable `_tail_`/`_lazy` names
    , localFnOrdinal : Int -- the next ordinal of a `_tail_`/`_lazy` name in `currentFuncName` (NAME_001)
    , localEvaluatorParams : Dict.Dict String (List MlirType) -- a local naming a known function -> its evaluator\'s parameter types
    , inlineBodies : Dict.Dict Int ( List ( Name.Name, Mono.MonoType ), Mono.MonoExpr )
    , lambdaSymbols : Dict.Dict Int String -- LambdaId uid -> stable lambda symbol (NAME_001); empty with names.stable off
    , ctorBySpec : Kv Int Mono.CtorShape
    , arity0BySpec : Kv Int Arity0Ref
    , fwdRefdLetNames : Set.Set String
    , tailRecLetBody : Maybe Mono.MonoExpr
    , splitAggParams : Dict.Dict String SplitParamInfo
    , sretPromoted : Kv Int SretInfo
    , psplitPromoted : Dict.Dict Int PsplitInfo
    , hashedPromoted : Kv Int HashedSpine.Template -- the specs with a `$hashed` worker (Compiler.GenerateMlir.HashedSpine)
    , sretTailLayout : Maybe Types.TupleLayout
    , sretTailCtor : Maybe Name.Name -- the constructor of a custom `$sret` result (S1), with `sretTailLayout`
    , ecoConfig : Config.EcoConfig
    , listTemplates : ListTemplate.Templates
    , entryMainSpec : Maybe Mono.SpecId
    , ctorCensus : CtorCensus.Table
    , nullable : Mono.LayoutMap Mono.NullableInfo
    , tagged : Mono.LayoutMap (List ( Name.Name, Mono.TagForm ))
    }


{-| The debug type graph built so far: a TypeId for every registered
`MonoType`, as `eco.dbg` uses for typed printing.

With `names.stable` on (NAME\_001, CGEN\_099) a TypeId is the type's stable
key, `StableNames.typeKey` (at least 2^32); a key another type already holds
(`typeKeysUsed`) crashes the compile, so `typeKeyCollisions` stays 0. `Compiler.GenerateMlir.TypeTable` writes the table's own
ids as ranks in key order and lists the keys in `type_keys`, and the backend's
`EcoDensifyTypeIds` rewrites the keys written in function bodies to those
ranks. With it off a TypeId is the dense first-use index, `nextTypeId`, which
counts the registered types either way.

With `names.typeDescs` on as well (CGEN\_109) a TypeId is the dense first-use
index again, but it never reaches the output: it is a handle for
`typeDescPairs`, which maps it to the type's descriptor key
(`StableNames.typeKeyPair`), and every site writes the key's symbol
(`typeIdAttr`, `typeDescSymbolOf`). There is no probing: a second layout key
with a pair another type holds (`typePairsUsed`) crashes the compile, and
`typeKeyCollisions` counts the types whose first lane alone another type
already holds (`typeKeysUsed` then holds first lanes), for information.

`typeInfos` lists the registered types newest first. `ctorShapes` gives the
constructors of each custom type, so that their field types are registered
too.

`printShapes` and `erasedKeys` are the graph's `repr` tables from
`EraseWrappers` (MONO_031): the constructors of the types as they were before
erasure, and the types it erased. The debug type graph describes a type by
`printShapes` first, so that a `Debug.toString` type from before erasure
(`CallInfo.printType`) is described in full, and an erased type as a wrapper.
Neither is used for heap layout, which reads `ctorShapes` only.

`used`, when it is `Just`, collects the types asked for since it was last
emptied, by TypeId: the types one output unit names, for its key record in the
fragment cache (`Compiler.GenerateMlir.UnitRecord`). It is `Nothing`, and costs
nothing, when the cache is off.

-}
type alias TypeRegistry =
    { nextTypeId : Int
    , typeIds : Mono.LayoutMap Int
    , typeInfos : List ( Int, Mono.MonoType )
    , typeKeysUsed : Set.Set Int
    , typeKeyCollisions : Int
    , typeDescPairs : Dict.Dict Int ( Int, Int )
    , typePairsUsed : Dict.Dict ( Int, Int ) Mono.MonoType
    , ctorShapes : Mono.LayoutMap (List Mono.CtorShape)
    , printShapes : Mono.LayoutMap (List Mono.CtorShape)
    , erasedKeys : Mono.LayoutMap ()
    , erasable : EraseWrappers.Erasable
    , nullable : Mono.LayoutMap Mono.NullableInfo
    , tagged : Mono.LayoutMap (List ( Name.Name, Mono.TagForm ))
    , repOverride : Dict.Dict Int Mono.MonoType -- test.permutePicks bit 2 only: the last-seen member of each class
    , repSwaps : Int -- test.permutePicks bit 2 only: times a later member differing from the representative was seen
    , used : Maybe (Dict.Dict Int Mono.MonoType)
    }


{-| The registered types, each with its representative: the first registered,
or under the probe `test.permutePicks` bit 2 the last seen.

Which member of a class is taken cannot reach the output. A class is one layout
(`Mono.eqLayout`), and every reader of a representative (`TypeTable`) hashes its
layout key or reads only its shape, field names and ABI, which the members of a
class share; what they differ in, lambda sets and boxed variables' ids, no
reader looks at. The probe swaps the representative and the gate compares.
-}
typeInfosResolved : TypeRegistry -> List ( Int, Mono.MonoType )
typeInfosResolved reg =
    if Dict.isEmpty reg.repOverride then
        reg.typeInfos

    else
        List.map (\( tid, mt ) -> ( tid, Dict.get tid reg.repOverride |> Maybe.withDefault mt )) reg.typeInfos


{-| Under the probe `test.permutePicks` bit 2, makes `mt` the representative of
its (already registered) class `typeId`, counting a swap when it differs from
the current one.
-}
noteRepresentative : Mono.MonoType -> Int -> Context -> Context
noteRepresentative mt typeId c =
    if Bitwise.and c.ecoConfig.test.permutePicks 2 == 0 then
        c

    else
        let
            reg =
                c.typeRegistry

            current =
                Dict.get typeId reg.repOverride
        in
        if current == Just mt then
            c

        else
            { c | typeRegistry = { reg | repOverride = Dict.insert typeId mt reg.repOverride, repSwaps = reg.repSwaps + 1 } }


{-| A lambda whose body is to be generated later as a function of its own.

`siblingMappings` are the let-bound names of the enclosing let chain the body
may refer to. `tailRecSelf` is `Just` the Elm name by which a local
tail-recursive function refers to itself, and `Nothing` for any other lambda.

-}
type alias PendingLambda =
    { name : String
    , captures : List ( Name.Name, Mono.MonoType )
    , params : List ( Name.Name, Mono.MonoType )
    , body : Mono.MonoExpr
    , returnType : Mono.MonoType
    , siblingMappings : Dict.Dict String VarInfo
    , tailRecSelf : Maybe String
    }


{-| Creates a context with zeroed counters, empty scope and accumulators, the
given signature table, and the given constructor shapes in its type graph.
Every other table is empty, `ecoConfig` is `Config.default` and
`listTemplates` is `ListTemplate.empty`, until a `with*` function installs it.
-}
initContext : Mono.SpecializationRegistry -> Array (Maybe FuncSignature) -> Mono.LayoutMap (List Mono.CtorShape) -> Context
initContext registry signatures initialCtorShapes =
    { nextVar = 0
    , nextOpId = 0
    , registry = registry
    , pendingLambdas = []
    , pendingFuncOps = []
    , signatures = signatures
    , varMappings = Dict.empty
    , currentLetSiblings = Dict.empty
    , kernelDecls = Dict.empty
    , ecoSystemManagers = Set.empty
    , typeRegistry =
        { emptyTypeRegistry
            | ctorShapes = initialCtorShapes
        }
    , decoderExprs = Dict.empty
    , currentFuncName = ""
    , localFnOrdinal = 0
    , localEvaluatorParams = Dict.empty
    , inlineBodies = Dict.empty
    , lambdaSymbols = Dict.empty
    , ctorBySpec = Kv.empty
    , arity0BySpec = Kv.empty
    , fwdRefdLetNames = Set.empty
    , tailRecLetBody = Nothing
    , splitAggParams = Dict.empty
    , sretPromoted = Kv.empty
    , psplitPromoted = Dict.empty
    , hashedPromoted = Kv.empty
    , sretTailLayout = Nothing
    , sretTailCtor = Nothing
    , ecoConfig = Config.default
    , listTemplates = ListTemplate.empty
    , entryMainSpec = Nothing
    , ctorCensus = CtorCensus.empty
    , nullable = Mono.layoutMapEmpty
    , tagged = Mono.layoutMapEmpty
    }


{-| Returns the context with the table of inlinable function bodies
installed: for each SpecId, the parameters and body of the function. Bytes
encoder fusion reads it to see into the functions an encoder calls.
-}
withInlineBodies : Dict.Dict Int ( List ( Name.Name, Mono.MonoType ), Mono.MonoExpr ) -> Context -> Context
withInlineBodies bodies ctx =
    { ctx | inlineBodies = bodies }


{-| Returns the context with the stable lambda symbols installed: for each
closure's LambdaId uid, the symbol `<owner>_lambda_<k>` it is emitted under
(`Compiler.IR.Mono.StableNames.lambdaSymbols`, NAME\_001). A uid missing from
the table is emitted under its legacy name `<home>_lambda_<uid>`.
-}
withLambdaSymbols : Dict.Dict Int String -> Context -> Context
withLambdaSymbols symbols ctx =
    { ctx | lambdaSymbols = symbols }


{-| Returns the context with the constructor census table installed
(`Compiler.GenerateMlir.CtorCensus`).
-}
withCtorCensus : CtorCensus.Table -> Context -> Context
withCtorCensus table ctx =
    { ctx | ctorCensus = table }


{-| Returns the context with the constructor shape of each constructor spec
installed, keyed by SpecId.
-}
withCtorBySpec : Kv Int Mono.CtorShape -> Context -> Context
withCtorBySpec d ctx =
    { ctx | ctorBySpec = d }


{-| Returns the context with the arity-0 constant table installed
(`Arity0Ref`), keyed by SpecId.
-}
withArity0BySpec : Kv Int Arity0Ref -> Context -> Context
withArity0BySpec d ctx =
    { ctx | arity0BySpec = d }


{-| Returns the context with the project configuration installed.
-}
withEcoConfig : Config.EcoConfig -> Context -> Context
withEcoConfig cfg ctx =
    { ctx | ecoConfig = cfg }


{-| Returns the context with the `List.map` template table installed.
-}
withListTemplates : ListTemplate.Templates -> Context -> Context
withListTemplates t ctx =
    { ctx | listTemplates = t }


{-| Returns the context knowing the SpecId of the program's `main`.
-}
withEntryMain : Mono.MainInfo -> Context -> Context
withEntryMain (Mono.StaticMain specId) ctx =
    { ctx | entryMainSpec = Just specId }


{-| The type graph with no types registered and TypeIds starting at 0.
-}
emptyTypeRegistry : TypeRegistry
emptyTypeRegistry =
    { nextTypeId = 0
    , typeIds = Mono.layoutMapEmpty
    , typeInfos = []
    , typeKeysUsed = Set.empty
    , typeKeyCollisions = 0
    , typeDescPairs = Dict.empty
    , typePairsUsed = Dict.empty
    , ctorShapes = Mono.layoutMapEmpty
    , printShapes = Mono.layoutMapEmpty
    , erasedKeys = Mono.layoutMapEmpty
    , erasable = EraseWrappers.erasableFromList []
    , repOverride = Dict.empty
    , repSwaps = 0
    , used = Nothing
    , nullable = Mono.layoutMapEmpty
    , tagged = Mono.layoutMapEmpty
    }


{-| Returns the constructors the debug type graph describes the custom type
`mt` with: from `printShapes` when it has the type, else from `ctorShapes`.
-}
printShapesOf : TypeRegistry -> Mono.MonoType -> List Mono.CtorShape
printShapesOf reg mt =
    case Mono.layoutMapGet mt reg.printShapes of
        Just shapes ->
            shapes

        Nothing ->
            Mono.layoutMapGet mt reg.ctorShapes |> Maybe.withDefault []


{-| Returns the context with the graph's `repr` tables from `EraseWrappers`
installed in its type registry.
-}
withReprInfo : Mono.ReprInfo -> Context -> Context
withReprInfo repr ctx =
    let
        reg =
            ctx.typeRegistry
    in
    { ctx
        | typeRegistry =
            { reg
                | printShapes = repr.printShapes
                , erasedKeys = repr.erasedKeys
                , erasable = erasableOf repr
                , nullable = repr.nullable
                , tagged = repr.tagged
            }
        , nullable = repr.nullable
        , tagged = repr.tagged
    }


{-| The wrappers `EraseWrappers` erased, each with the field type it became,
from the graph's `repr` tables.
-}
erasableOf : Mono.ReprInfo -> EraseWrappers.Erasable
erasableOf repr =
    Mono.layoutMapFoldl
        (\key _ acc ->
            case Mono.layoutMapGet key repr.printShapes of
                Just [ { fieldTypes } ] ->
                    case fieldTypes of
                        [ field ] ->
                            ( key, field ) :: acc

                        _ ->
                            acc

                _ ->
                    acc
        )
        []
        repr.erasedKeys
        |> EraseWrappers.erasableFromList


{-| Returns the declaration index and form of the constructor `ctorName` of `t`
when `t` is a tagged union (`Compiler.MonoOpt.TaggedUnions`, HEAP_086), and
`Nothing` otherwise.
-}
tagFormOf : Context -> Mono.MonoType -> Name.Name -> Maybe ( Int, Mono.TagForm )
tagFormOf ctx t ctorName =
    case t of
        Mono.MCustom _ _ _ ->
            case Mono.layoutMapGet t ctx.tagged of
                Just forms ->
                    case ( List.filter (\( n, _ ) -> n == ctorName) forms, Mono.layoutMapGet t ctx.typeRegistry.ctorShapes ) of
                        ( ( _, form ) :: _, Just shapes ) ->
                            case List.filter (\sh -> sh.name == ctorName) shapes of
                                sh :: _ ->
                                    Just ( sh.tag, form )

                                [] ->
                                    Nothing

                        _ ->
                            Nothing

                Nothing ->
                    Nothing

        _ ->
            Nothing


{-| Returns whether `t` is a tagged union (HEAP_086).
-}
isTagged : Context -> Mono.MonoType -> Bool
isTagged ctx t =
    case t of
        Mono.MCustom _ _ _ ->
            Mono.layoutMapMember t ctx.tagged

        _ ->
            False


{-| Returns the constructor forms of the type `printType` of the debug type graph
when its erased form is a tagged union (HEAP_086), as `nullableOfPrintType`
does for nullable types (and, as there, `Nothing` for an erased wrapper).
-}
taggedOfPrintType : TypeRegistry -> Mono.MonoType -> Maybe (List ( Name.Name, Mono.TagForm ))
taggedOfPrintType reg printType =
    case printType of
        Mono.MCustom _ _ _ ->
            if Mono.layoutMapMember printType reg.erasedKeys then
                Nothing

            else
                Mono.layoutMapGet (EraseWrappers.eraseType reg.erasable printType) reg.tagged

        _ ->
            Nothing


{-| Returns how the type `printType` of the debug type graph is represented when
its erased form (`EraseWrappers.eraseType`) is nullable: a type registered for
printing keeps its erased wrappers (`Maybe (Box String)`), while `nullable` is
keyed by the types after erasure (`Maybe String`). An erased wrapper is
`Nothing`: it is described as a wrapper (`TKWrapper`), and its field's type
carries the representation, so `W` of `type W = W (Maybe String)` still prints
its constructor although its erased form is nullable.
-}
nullableOfPrintType : TypeRegistry -> Mono.MonoType -> Maybe Mono.NullableInfo
nullableOfPrintType reg printType =
    case printType of
        Mono.MCustom _ _ _ ->
            if Mono.layoutMapMember printType reg.erasedKeys then
                Nothing

            else
                Mono.layoutMapGet (EraseWrappers.eraseType reg.erasable printType) reg.nullable

        _ ->
            Nothing


{-| Returns how the type `t` is represented when `NullableMaybe` made it
nullable (REP_CONSTANT_003), and `Nothing` otherwise.
-}
nullableInfo : Context -> Mono.MonoType -> Maybe Mono.NullableInfo
nullableInfo ctx t =
    case t of
        Mono.MCustom _ _ _ ->
            Mono.layoutMapGet t ctx.nullable

        _ ->
            Nothing


{-| Returns the TypeId of `monoType`, registering it first if it is new.

Registering a type registers the new types reached from it first, so they
get smaller TypeIds than it does. The nested types of a custom
type are its type arguments and its constructors' field types, leaving out a
field of the custom type itself. The types are explored with an explicit
worklist rather than by recursion, so a deeply nested type does not
overflow the stack.

-}
getOrCreateTypeIdForMonoType : Mono.MonoType -> Context -> ( Int, Context )
getOrCreateTypeIdForMonoType monoType ctx =
    let
        getNestedTypes : Mono.MonoType -> Context -> List Mono.MonoType
        getNestedTypes mt c =
            case mt of
                Mono.MList elemType ->
                    [ Hash.value elemType ]

                Mono.MTuple elementTypes ->
                    List.map Hash.value (Mono.tupleToList elementTypes)

                Mono.MRecord fields ->
                    List.map Hash.value (Dict.values fields)

                Mono.MCustom _ _ args ->
                    let
                        ctorShapesForType =
                            printShapesOf c.typeRegistry mt

                        fieldTypes =
                            List.concatMap .fieldTypes ctorShapesForType
                                |> List.filter
                                    (\ft ->
                                        not (Mono.eqKeyLayout ft mt)
                                    )
                    in
                    List.map Hash.value args ++ fieldTypes

                Mono.MFunction _ argTypes resultType ->
                    List.map Hash.value (argTypes ++ [ resultType ])

                Mono.MInt ->
                    []

                Mono.MFloat ->
                    []

                Mono.MChar ->
                    []

                Mono.MBool ->
                    []

                Mono.MString ->
                    []

                Mono.MUnit ->
                    []

                Mono.MVar _ _ ->
                    []

        -- Only called on types processWorklist queued: none is registered,
        -- and none is queued twice.
        registerSingleType : Mono.MonoType -> Context -> Context
        registerSingleType mt c =
            let
                reg =
                    c.typeRegistry

                -- With names.typeDescs: the descriptor key, never probed
                -- (CGEN_114). Else the stable key (NAME_001), a clash of which
                -- crashes: probing past it would make the key depend on which
                -- type was registered first (plans/incremental-front-end-03-order-free-output.md
                -- B6). With names.stable off, the dense first-use index.
                descPair =
                    if Config.typeDescsOn c.ecoConfig.names then
                        let
                            pair =
                                StableNames.typeKeyPair mt
                        in
                        case Dict.get pair reg.typePairsUsed of
                            Just other ->
                                crash
                                    ("Context.getOrCreateTypeIdForMonoType: stable type key clash: "
                                        ++ StableNames.typeDescSymbol pair
                                        ++ " is the key of two types, "
                                        ++ Mono.monoTypeToDebugString other
                                        ++ " and "
                                        ++ Mono.monoTypeToDebugString mt
                                        ++ " (CGEN_114)"
                                    )

                            Nothing ->
                                Just pair

                    else
                        Nothing

                ( typeId, keysUsed, collisions ) =
                    case descPair of
                        Just ( laneA, _ ) ->
                            ( reg.nextTypeId
                            , Set.insert laneA reg.typeKeysUsed
                            , if Set.member laneA reg.typeKeysUsed then
                                reg.typeKeyCollisions + 1

                              else
                                reg.typeKeyCollisions
                            )

                        Nothing ->
                            typeIdNoDesc ()

                -- A function, so that it is not evaluated with names.typeDescs on.
                typeIdNoDesc () =
                    if c.ecoConfig.names.stable then
                        let
                            wanted =
                                StableNames.typeKey mt

                            key =
                                if Set.member wanted reg.typeKeysUsed then
                                    crash
                                        ("Context.getOrCreateTypeIdForMonoType: stable type key clash: "
                                            ++ String.fromInt wanted
                                            ++ " is the key of two types, one of them "
                                            ++ Mono.monoTypeToDebugString mt
                                            ++ " (NAME_001)"
                                        )

                                else
                                    wanted
                        in
                        ( key
                        , Set.insert key reg.typeKeysUsed
                        , reg.typeKeyCollisions
                        )

                    else
                        ( reg.nextTypeId, reg.typeKeysUsed, reg.typeKeyCollisions )

                newReg =
                    { reg
                        | nextTypeId = reg.nextTypeId + 1
                        , typeIds = Mono.layoutMapInsert mt typeId reg.typeIds
                        , typeInfos = ( typeId, mt ) :: reg.typeInfos
                        , repOverride =
                            if Bitwise.and c.ecoConfig.test.permutePicks 2 /= 0 then
                                Dict.insert typeId mt reg.repOverride

                            else
                                reg.repOverride
                        , typeKeysUsed = keysUsed
                        , typeKeyCollisions = collisions
                        , typeDescPairs =
                            case descPair of
                                Just pair ->
                                    Dict.insert typeId pair reg.typeDescPairs

                                Nothing ->
                                    reg.typeDescPairs
                        , typePairsUsed =
                            case descPair of
                                Just pair ->
                                    Dict.insert pair mt reg.typePairsUsed

                                Nothing ->
                                    reg.typePairsUsed
                    }
            in
            { c | typeRegistry = newReg }

        -- toRegister is in reverse discovery order, so a fold registers the
        -- starting type last; queued is the set of types already in it.
        processWorklist : List Mono.MonoType -> List Mono.MonoType -> Mono.LayoutMap () -> Context -> Context
        processWorklist pending toRegister queued c =
            case pending of
                [] ->
                    List.foldl registerSingleType c toRegister

                current :: rest ->
                    if Mono.layoutMapMember current c.typeRegistry.typeIds then
                        processWorklist rest toRegister queued (noteRepresentative current (Mono.layoutMapGet current c.typeRegistry.typeIds |> Maybe.withDefault -1) c)

                    else if Mono.layoutMapMember current queued then
                        processWorklist rest toRegister queued c

                    else
                        let
                            nested =
                                getNestedTypes current c
                        in
                        processWorklist (nested ++ rest)
                            (current :: toRegister)
                            (Mono.layoutMapInsert current () queued)
                            c
    in
    case Mono.layoutMapGet monoType ctx.typeRegistry.typeIds of
        Just typeId ->
            ( typeId, noteUsed monoType typeId (noteRepresentative monoType typeId ctx) )

        Nothing ->
            let
                finalCtx =
                    processWorklist [ monoType ] [] Mono.layoutMapEmpty ctx
            in
            -- monoType was not registered, so processWorklist registered it.
            case Mono.layoutMapGet monoType finalCtx.typeRegistry.typeIds of
                Just typeId ->
                    ( typeId, noteUsed monoType typeId finalCtx )

                Nothing ->
                    crash "Context.getOrCreateTypeIdForMonoType: a type was not registered by its own registration"


{-| Adds `monoType`, whose TypeId is `typeId`, to the types asked for
(`TypeRegistry.used`), when they are collected.
-}
noteUsed : Mono.MonoType -> Int -> Context -> Context
noteUsed monoType typeId ctx =
    case ctx.typeRegistry.used of
        Nothing ->
            ctx

        Just used ->
            if Dict.member typeId used then
                ctx

            else
                let
                    reg =
                        ctx.typeRegistry
                in
                { ctx | typeRegistry = { reg | used = Just (Dict.insert typeId monoType used) } }


{-| `ctx` with the types asked for (`TypeRegistry.used`) collected from here on,
starting from none.
-}
collectUsedTypes : Context -> Context
collectUsedTypes ctx =
    let
        reg =
            ctx.typeRegistry
    in
    { ctx | typeRegistry = { reg | used = Just Dict.empty } }


{-| The types asked for since `collectUsedTypes`, in the order of their
descriptor keys, which does not depend on what else the build registered. Needs
`names.typeDescs`.
-}
usedTypes : Context -> List Mono.MonoType
usedTypes ctx =
    ctx.typeRegistry.used
        |> Maybe.withDefault Dict.empty
        |> Dict.foldl (\typeId t acc -> ( Dict.get typeId ctx.typeRegistry.typeDescPairs |> Maybe.withDefault ( 0, 0 ), t ) :: acc) []
        |> List.sortBy Tuple.first
        |> List.map Tuple.second


{-| Whether code generation writes type descriptors (`names.typeDescs` with
`names.stable`, CGEN\_109, `Config.typeDescsOn`) rather than a type table.
-}
typeDescsOn : Context -> Bool
typeDescsOn ctx =
    Config.typeDescsOn ctx.ecoConfig.names


{-| The descriptor symbol (`__eco_type_<A>_<B>`, CGEN\_109) of the type whose
TypeId is `typeId`, with `names.typeDescs` on. Crashes on a TypeId that has no
descriptor key: one not from `getOrCreateTypeIdForMonoType`, or any TypeId
with the flag off.
-}
typeDescSymbolOf : Context -> Int -> String
typeDescSymbolOf ctx typeId =
    case Dict.get typeId ctx.typeRegistry.typeDescPairs of
        Just pair ->
            StableNames.typeDescSymbol pair

        Nothing ->
            crash ("Context.typeDescSymbolOf: type id " ++ String.fromInt typeId ++ " has no type descriptor (CGEN_114)")


{-| How an attribute names the type whose TypeId is `typeId`: its descriptor
symbol with `names.typeDescs` on (CGEN\_109), otherwise the TypeId itself as
an untyped integer (a key with `names.stable` on, CGEN\_099).
-}
typeIdAttr : Context -> Int -> MlirAttr
typeIdAttr ctx typeId =
    if typeDescsOn ctx then
        SymbolRefAttr (typeDescSymbolOf ctx typeId)

    else
        IntAttr Nothing typeId


{-| Returns the context in which to generate the next alternative region of
a branch op: `afterPrevious`, the context after the previous alternative,
with `varMappings` and `localEvaluatorParams` taken from `base`, the context
before the branch op.
-}
ctxForSiblingRegion : Context -> Context -> Context
ctxForSiblingRegion base afterPrevious =
    { afterPrevious
        | varMappings = base.varMappings
        , localEvaluatorParams = base.localEvaluatorParams
    }


{-| Returns the context in which to continue after a branch op: `afterBranch`,
the context after its last alternative, with `varMappings` taken from `base`,
the context before the op. `localEvaluatorParams` is left as `afterBranch` has
it.
-}
ctxAfterBranchOp : Context -> Context -> Context
ctxAfterBranchOp base afterBranch =
    { afterBranch
        | varMappings = base.varMappings
    }


{-| Returns a new SSA variable name, and the context with it counted.
-}
freshVar : Context -> ( String, Context )
freshVar ctx =
    let
        varName =
            "%" ++ String.fromInt ctx.nextVar
    in
    ( varName
    , { ctx | nextVar = ctx.nextVar + 1 }
    )


{-| Returns a new operation id, and the context with it counted.
-}
freshOpId : Context -> ( String, Context )
freshOpId ctx =
    ( "op" ++ String.fromInt ctx.nextOpId
    , { ctx | nextOpId = ctx.nextOpId + 1 }
    )


{-| Returns the SSA variable bound to `name` in `varMappings`, and its MLIR
type. Crashes the compile if `name` is not bound, naming the function being
generated.
-}
lookupVar : Context -> String -> ( String, MlirType )
lookupVar ctx name =
    case Dict.get name ctx.varMappings of
        Just info ->
            ( info.ssaVar, info.mlirType )

        Nothing ->
            crash
                ("lookupVar: unbound variable "
                    ++ name
                    ++ " [in "
                    ++ ctx.currentFuncName
                    ++ "; in-scope mono_inline: "
                    ++ String.join "," (List.filter (String.startsWith "mono_inline") (Dict.keys ctx.varMappings))
                    ++ "]"
                )


{-| Returns the context with `name` bound to `ssaVar` of type `mlirTy`.
-}
addVarMapping : String -> String -> MlirType -> Context -> Context
addVarMapping name ssaVar mlirTy ctx =
    let
        info : VarInfo
        info =
            { ssaVar = ssaVar
            , mlirType = mlirTy
            }
    in
    { ctx | varMappings = Dict.insert name info ctx.varMappings }


{-| Returns the context with `expr` recorded as the expression bound to
`name`, so that bytes decoder fusion can see through a variable to the
decoder it names.
-}
addDecoderExpr : String -> Mono.MonoExpr -> Context -> Context
addDecoderExpr name expr ctx =
    { ctx | decoderExprs = Dict.insert name expr ctx.decoderExprs }



-- ======= KERNEL DECLARATION TRACKING


{-| The declaration recorded for one kernel symbol: its ABI argument and
result types, and whether it is a gc-leaf.

`gcLeaf` is `True` only when the kernel's row in `KernelFacts` is
`gcLeafEligible`; it is `False` for a kernel with no row. Both registrations
look the row up from the symbol (`kernelGcLeafOfSymbol`), through
`KernelFacts.lookupSymbol`, which drops an `_Int`, `_Float` or `_Char` suffix,
so the fact is a function of the symbol (plans/incremental-front-end-04-mlir-fragment-cache.md C2).

-}
type alias KernelDeclInfo =
    { symbolName : String
    , abiArgTypes : List MlirType
    , abiResultType : MlirType
    , gcLeaf : Bool
    }


{-| Returns the context with kernel symbol `name` recorded as a declaration
whose ABI is the call site's own MLIR types. It is a gc-leaf when the symbol's
`KernelFacts` row (`kernelGcLeafOfSymbol`) is `gcLeafEligible`, as for
`registerKernelInstance`.

Crashes the compile if `name` is already recorded with different argument or
result types.

-}
registerKernelCall : Context -> String -> List MlirType -> MlirType -> Context
registerKernelCall ctx name callSiteArgTypes callSiteReturnType =
    insertKernelDecl ctx
        { symbolName = name
        , abiArgTypes = callSiteArgTypes
        , abiResultType = callSiteReturnType
        , gcLeaf = kernelGcLeafOfSymbol name
        }


{-| Whether the declaration of the kernel symbol `name` is a gc-leaf: its
`KernelFacts` row (`KernelFacts.lookupSymbol`, which drops an ABI suffix) is
`gcLeafEligible`. A function of the symbol alone, so that every output unit
that declares the kernel writes the same declaration
(plans/incremental-front-end-04-mlir-fragment-cache.md C2).
-}
kernelGcLeafOfSymbol : String -> Bool
kernelGcLeafOfSymbol name =
    KernelFacts.lookupSymbol name
        |> Maybe.map KernelFacts.gcLeafEligible
        |> Maybe.withDefault False


{-| Returns the ABI that `KernelAbi.deriveKernelInstanceAbi` gives the kernel
instance `key`, and the context with its declaration recorded. The
declaration is a gc-leaf when the `KernelFacts` row of its symbol is
`gcLeafEligible` (`kernelGcLeafOfSymbol`).

Crashes the compile if the symbol is already recorded with different
argument or result types.

-}
registerKernelInstance : KernelAbi.KernelInstanceKey -> Context -> ( KernelAbi.KernelInstanceAbi, Context )
registerKernelInstance key ctx =
    let
        abi : KernelAbi.KernelInstanceAbi
        abi =
            KernelAbi.deriveKernelInstanceAbi key

        info : KernelDeclInfo
        info =
            { symbolName = abi.symbolName
            , abiArgTypes = abi.abiArgTypes
            , abiResultType = abi.abiResultType
            , gcLeaf = kernelGcLeafOfSymbol abi.symbolName
            }
    in
    ( abi, insertKernelDecl ctx info )


{-| Returns the context with `info` recorded for its symbol. When the symbol is
already recorded with the same types, the entry is kept and becomes a
gc-leaf if `info` is one; with different types, the compile crashes.
-}
insertKernelDecl : Context -> KernelDeclInfo -> Context
insertKernelDecl ctx info =
    case Dict.get info.symbolName ctx.kernelDecls of
        Nothing ->
            { ctx | kernelDecls = Dict.insert info.symbolName info ctx.kernelDecls }

        Just existing ->
            if existing.abiArgTypes == info.abiArgTypes && existing.abiResultType == info.abiResultType then
                if info.gcLeaf && not existing.gcLeaf then
                    { ctx | kernelDecls = Dict.insert info.symbolName { existing | gcLeaf = True } ctx.kernelDecls }

                else
                    ctx

            else
                let
                    showTypes ts =
                        ts |> List.map Types.mlirTypeToString |> String.join ", "
                in
                crash
                    ("Kernel signature mismatch for "
                        ++ info.symbolName
                        ++ ": existing ("
                        ++ showTypes existing.abiArgTypes
                        ++ " -> "
                        ++ Types.mlirTypeToString existing.abiResultType
                        ++ ") vs new ("
                        ++ showTypes info.abiArgTypes
                        ++ " -> "
                        ++ Types.mlirTypeToString info.abiResultType
                        ++ ") [in "
                        ++ ctx.currentFuncName
                        ++ "]"
                    )



-- ====== SIGNATURE EXTRACTION


{-| Returns what a function of type `monoType` returns once given its first
`numParams` arguments.

A _staged_ definition takes fewer parameters than its type has arrows:
`mk : Int -> Int -> Int` defined as `mk a = \b -> ...` has one parameter, and
returns `Int -> Int`. The arguments beyond `numParams` therefore stay in the
result as a function type. With `numParams` at least the number of arguments,
or a `monoType` that is not a function, the result is the final result type.

-}
residualResultType : Int -> Mono.MonoType -> Mono.MonoType
residualResultType numParams monoType =
    case monoType of
        Mono.MFunction anno _ _ ->
            let
                ( allArgTypes, finalLeaf ) =
                    Mono.decomposeFunctionType monoType
            in
            if List.length allArgTypes > numParams then
                -- The rebuilt function type keeps the outer arrow's annotation.
                Mono.mFunction anno (List.drop numParams allArgTypes) finalLeaf

            else
                finalLeaf

        _ ->
            monoType


{-| Returns the result type of the outermost stage of a function type (which
may itself be a function type), or the type itself when it is not a function
type. A closure's type is always a function type.
-}
closureResultType : Mono.MonoType -> Mono.MonoType
closureResultType monoType =
    case monoType of
        Mono.MFunction _ _ retType ->
            Hash.value retType

        _ ->
            monoType


{-| Returns the signature of `node`.

A closure or tail-recursive function takes its own parameters, and its
result is the residual result type. Any other definition or port, and an
enum, has no parameters; a constructor's parameters are its field types; an
extern or manager leaf of function type takes all its arrows as parameters,
and one of any other type has none.

-}
extractNodeSignature : Mono.MonoNode -> FuncSignature
extractNodeSignature node =
    let
        closureOr : Mono.MonoExpr -> Mono.MonoType -> FuncSignature
        closureOr expr monoType =
            case expr of
                Mono.MonoClosure closureInfo _ _ ->
                    { paramTypes = List.map Tuple.second closureInfo.params
                    , returnType = residualResultType (List.length closureInfo.params) monoType
                    , evaluatorBoxesAll = False
                    }

                _ ->
                    { paramTypes = []
                    , returnType = monoType
                    , evaluatorBoxesAll = False
                    }

        external : Mono.MonoType -> FuncSignature
        external monoType =
            case monoType of
                Mono.MFunction _ _ _ ->
                    let
                        ( argMonoTypes, resultMonoType ) =
                            Mono.decomposeFunctionType monoType
                    in
                    { paramTypes = argMonoTypes
                    , returnType = resultMonoType
                    , evaluatorBoxesAll = True
                    }

                _ ->
                    { paramTypes = []
                    , returnType = monoType
                    , evaluatorBoxesAll = True
                    }
    in
    case node of
        Mono.MonoDefine expr monoType ->
            closureOr expr monoType

        Mono.MonoTailFunc params _ monoType ->
            { paramTypes = List.map Tuple.second params
            , returnType = residualResultType (List.length params) monoType
            , evaluatorBoxesAll = False
            }

        Mono.MonoCtor _ ctorShape monoType ->
            { paramTypes = ctorShape.fieldTypes
            , returnType = monoType
            , evaluatorBoxesAll = False
            }

        Mono.MonoEnum _ _ _ monoType ->
            { paramTypes = []
            , returnType = monoType
            , evaluatorBoxesAll = False
            }

        Mono.MonoExtern monoType ->
            external monoType

        Mono.MonoManagerLeaf _ monoType ->
            external monoType

        Mono.MonoPortIncoming expr monoType ->
            closureOr expr monoType

        Mono.MonoPortOutgoing expr monoType ->
            closureOr expr monoType


{-| Returns the signature table for `nodes`, indexed like it: `Nothing` for
an absent node.
-}
buildSignatures : Array (Maybe Mono.MonoNode) -> Array (Maybe FuncSignature)
buildSignatures nodes =
    Array.map (Maybe.map extractNodeSignature) nodes


{-| Returns the signature of the node of `specId`. Every SpecId that reaches
code generation has a node (MONO\_011), so a missing one crashes the compile.
-}
signatureOf : Int -> Context -> FuncSignature
signatureOf specId ctx =
    case Array.get specId ctx.signatures of
        Just (Just sig) ->
            sig

        _ ->
            crash ("Context.signatureOf: MONO_011 no node for SpecId " ++ String.fromInt specId)
