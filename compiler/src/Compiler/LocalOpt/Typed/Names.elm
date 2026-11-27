module Compiler.LocalOpt.Typed.Names exposing
    ( Tracker
    , run
    , generate
    , registerGlobal, registerKernel, registerCtor, registerDebug
    , registerField, registerFieldDict, registerFieldList
    , pure, map, andThen, traverse, traverseMaybe
    , withVarTypes, lookupLocalType
    )

{-| The state that typed local optimization carries while it rewrites code,
and the operations that read and change it.

Optimizing an expression produces more than the new expression. It also has to
record which other definitions the result refers to, its _dependencies_, so
that later phases know what to include, and it has to invent names for
temporaries it introduces. On the typed path it also needs the type of every
local variable it meets, because each optimized node carries a type and a local
reference is typed by its binding.

`Tracker` is a state monad holding all three. `run` starts it with a counter of
0 and everything empty, and returns the dependencies and the result.

Unlike `Compiler.LocalOpt.Erased.Names`, it keeps no record field use counts:
only the JavaScript backend reads those, from the erased graph, so the
`registerField*` functions here only return their value.

The _local type environment_ is a map from local variable names to their types.
It is scoped: `withVarTypes` adds bindings for one sub-computation and puts the
previous environment back after it, and `lookupLocalType` reads it, crashing
when a name is absent.

The `register*` functions other than `registerField*` add a dependency and, for
a reference, return the optimized expression that stands for it.


# Core Type

@docs Tracker


# Running

@docs run


# Name Generation

@docs generate


# Dependency Registration

@docs registerGlobal, registerKernel, registerCtor, registerDebug
@docs registerField, registerFieldDict, registerFieldList


# Monad Operations

@docs pure, map, andThen, traverse, traverseMaybe


# Local Type Environment

@docs withVarTypes, lookupLocalType

-}

import Compiler.Core.Annotation as A
import Compiler.Core.Index as Index
import Compiler.Core.Name as Name exposing (Name)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.TypeVars as Vars
import Control.Loop exposing (Step(..))
import Data.Set as EverySet exposing (EverySet)
import Dict exposing (Dict)
import System.Crash exposing (crash)



-- ====== CORE TYPE ======


{-| A computation producing an `a` that reads and updates the optimizer's
state: the counter for fresh names, the set of global dependencies, and the
local type environment.

Values are built with `pure`, `generate`, the `register*` functions and
`lookupLocalType`, combined with `map`, `andThen`, `traverse`,
`traverseMaybe` and `withVarTypes`, and executed with `run`.

-}
type Tracker a
    = Tracker
        (Int
         -> EverySet String TOpt.Global
         -> Dict Name (Can.Type Name)
         -> TResult a
        )


{-| The state after a `Tracker` step, together with the value it produced.
-}
type TResult a
    = TResult TResultProps a


{-| The three pieces of state a `Tracker` threads. `uid` is the index the next
fresh name will use.
-}
type alias TResultProps =
    { uid : Int
    , deps : EverySet String TOpt.Global
    , locals : Dict Name (Can.Type Name)
    }


{-| Builds a `TResult` from the three pieces of state and the value.
-}
tResult : Int -> EverySet String TOpt.Global -> Dict Name (Can.Type Name) -> a -> TResult a
tResult uid deps locals value =
    TResult { uid = uid, deps = deps, locals = locals } value



-- ====== RUNNING ======


{-| Runs a `Tracker` from a counter of 0, no dependencies and an empty local
type environment, and returns the dependencies it registered and its result.

Each run starts the counter again, so names from `generate` are unique only
within one run.

-}
run : Tracker a -> ( EverySet String TOpt.Global, a )
run (Tracker k) =
    case k 0 EverySet.empty Dict.empty of
        TResult props value ->
            ( props.deps, value )



-- ====== NAME GENERATION ======


{-| Returns a fresh name, `_v` followed by the counter, and advances the counter.

The names are distinct within one `run`, and a later run starts again from
`_v0`. They cannot collide with a name from source code, which cannot begin
with an underscore.

-}
generate : Tracker Name
generate =
    Tracker <|
        \uid deps locals ->
            tResult (uid + 1) deps locals (Name.fromVarIndex uid)



-- ====== DEPENDENCY REGISTRATION ======


{-| Returns `value`, after registering a dependency on the kernel module `home`.

The dependency is on the module as a whole, as `TOpt.toKernelGlobal` names it,
not on any one function in it.

-}
registerKernel : Name -> a -> Tracker a
registerKernel home value =
    Tracker <|
        \uid deps locals ->
            tResult uid (EverySet.insert TOpt.toComparableGlobal (TOpt.toKernelGlobal home) deps) locals value


{-| Returns a `VarGlobal` reference to `name` in module `home`, with type
`itype` and solver variable `tvar`, after registering it as a dependency.
-}
registerGlobal : A.Region -> ModuleName.Canonical -> Name -> Can.Type Name -> Maybe Vars.Variable -> Tracker (TOpt.Expr Name)
registerGlobal region home name itype tvar =
    Tracker <|
        \uid deps locals ->
            let
                global : TOpt.Global
                global =
                    TOpt.Global home name
            in
            tResult uid (EverySet.insert TOpt.toComparableGlobal global deps) locals (TOpt.VarGlobal region global { tipe = itype, tvar = tvar })


{-| Returns a `VarDebug` reference to the `Debug` function `name`, with type
`itype` and solver variable `tvar`, after registering that function of the
`Debug` module as a dependency.

`home` is carried in the `VarDebug`, not used for the dependency, and the
reference's optional name is `Nothing`.

-}
registerDebug : Name -> ModuleName.Canonical -> A.Region -> Can.Type Name -> Maybe Vars.Variable -> Tracker (TOpt.Expr Name)
registerDebug name home region itype tvar =
    Tracker <|
        \uid deps locals ->
            let
                global : TOpt.Global
                global =
                    TOpt.Global ModuleName.debug name
            in
            tResult uid (EverySet.insert TOpt.toComparableGlobal global deps) locals (TOpt.VarDebug region name home Nothing { tipe = itype, tvar = tvar })


{-| Returns a reference to the constructor `name` of module `home`, after
registering the constructor as a dependency. The reference's form follows
`opts`, the shape of the constructor's type (see `Can.CtorOpts`).

For `Normal` it is a `VarGlobal`. For `Enum` it is a `VarEnum` carrying
`index`, except that `True` and `False` of `Basics` become a `Bool` literal
whose type is `Bool` rather than `itype`. For `Unbox` it is a `VarBox`, and
`Basics.identity` is registered as a dependency as well.

-}
registerCtor : A.Region -> ModuleName.Canonical -> A.Located Name -> Index.ZeroBased -> Can.CtorOpts -> Can.Type Name -> Maybe Vars.Variable -> Tracker (TOpt.Expr Name)
registerCtor region home (A.At _ name) index opts itype tvar =
    Tracker <|
        \uid deps locals ->
            let
                global : TOpt.Global
                global =
                    TOpt.Global home name

                newDeps : EverySet String TOpt.Global
                newDeps =
                    EverySet.insert TOpt.toComparableGlobal global deps
            in
            case opts of
                Can.Normal ->
                    tResult uid newDeps locals (TOpt.VarGlobal region global { tipe = itype, tvar = tvar })

                Can.Enum ->
                    let
                        boolType =
                            Can.TType ModuleName.basics "Bool" []

                        meta =
                            { tipe = itype, tvar = tvar }

                        boolMeta =
                            { tipe = boolType, tvar = tvar }
                    in
                    tResult uid newDeps locals <|
                        case name of
                            "True" ->
                                if home == ModuleName.basics then
                                    TOpt.Bool region True boolMeta

                                else
                                    TOpt.VarEnum region global index meta

                            "False" ->
                                if home == ModuleName.basics then
                                    TOpt.Bool region False boolMeta

                                else
                                    TOpt.VarEnum region global index meta

                            _ ->
                                TOpt.VarEnum region global index meta

                Can.Unbox ->
                    tResult uid (EverySet.insert TOpt.toComparableGlobal identity newDeps) locals (TOpt.VarBox region global { tipe = itype, tvar = tvar })


{-| The global for `Basics.identity`, which `registerCtor` adds as a dependency
of every `Unbox` constructor.
-}
identity : TOpt.Global
identity =
    TOpt.Global ModuleName.basics Name.identity_


{-| Returns `value`. A field use is not counted on the typed path (see the
module docstring); the erased path's `registerField` counts it.
-}
registerField : Name -> a -> Tracker a
registerField _ value =
    pure value


{-| Returns `value`, as `registerField` does for each key of the dictionary.
-}
registerFieldDict : Dict Name v -> a -> Tracker a
registerFieldDict _ value =
    pure value


{-| Returns `value`, as `registerField` does for each name in the list.
-}
registerFieldList : List Name -> a -> Tracker a
registerFieldList _ value =
    pure value



-- ====== LOCAL TYPE ENVIRONMENT ======


{-| Runs the given computation with `bindings` added to the local type
environment, and afterwards restores the environment it started with.

A binding replaces any type the name already had, and a later binding in the
list replaces an earlier one of the same name. The counter and dependencies the
computation leaves are kept.

-}
withVarTypes : List ( Name, Can.Type Name ) -> Tracker a -> Tracker a
withVarTypes bindings (Tracker inner) =
    Tracker <|
        \uid deps locals ->
            let
                extendedLocals =
                    List.foldl (\( name, itype ) acc -> Dict.insert name itype acc) locals bindings
            in
            case inner uid deps extendedLocals of
                TResult props value ->
                    tResult props.uid props.deps locals value


{-| Returns the type of the local variable `name` from the local type
environment, and crashes if the name has no binding there.
-}
lookupLocalType : Name -> Tracker (Can.Type Name)
lookupLocalType name =
    Tracker <|
        \uid deps locals ->
            case Dict.get name locals of
                Just itype ->
                    tResult uid deps locals itype

                Nothing ->
                    crash ("Local variable not in scope: " ++ name)



-- ====== MONAD OPERATIONS ======


{-| Returns a computation with the same effect on the state, whose result is
`func` applied to the original result.
-}
map : (a -> b) -> Tracker a -> Tracker b
map func (Tracker kv) =
    Tracker <|
        \n d l ->
            case kv n d l of
                TResult props value ->
                    tResult props.uid props.deps props.locals (func value)


{-| Returns a computation that leaves the state unchanged and produces `value`.
-}
pure : a -> Tracker a
pure value =
    Tracker (\n d l -> tResult n d l value)


{-| Returns a computation that runs the given one, passes its result to
`callback`, and runs the computation `callback` returns on the state the first
left, the local type environment included.
-}
andThen : (a -> Tracker b) -> Tracker a -> Tracker b
andThen callback (Tracker k) =
    Tracker <|
        \n d l ->
            case k n d l of
                TResult props a ->
                    case callback a of
                        Tracker kb ->
                            kb props.uid props.deps props.locals


{-| Returns a computation that runs `callback` on `loopState`, and again on each
new state it returns as `Loop`, threading the tracker state through, until it
returns `Done`, whose value is the result. It runs without growing the stack.
-}
loop : (state -> Tracker (Step state a)) -> state -> Tracker a
loop callback loopState =
    Tracker
        (\n d l ->
            loopHelper callback loopState n d l
        )


{-| Runs the loop of `loop` from `loopState` and the given tracker state.
-}
loopHelper :
    (state -> Tracker (Step state a))
    -> state
    -> Int
    -> EverySet String TOpt.Global
    -> Dict Name (Can.Type Name)
    -> TResult a
loopHelper callback loopState n d l =
    case callback loopState of
        Tracker k ->
            case k n d l of
                TResult props (Loop newState) ->
                    loopHelper callback newState props.uid props.deps props.locals

                TResult props (Done a) ->
                    TResult props a


{-| Returns a computation that runs `func` on each element of `list` from left
to right, threading the state through, and produces the results in list order.
-}
traverse : (a -> Tracker b) -> List a -> Tracker (List b)
traverse func list =
    loop
        (\( remaining, acc ) ->
            case remaining of
                [] ->
                    pure (Done (List.reverse acc))

                a :: rest ->
                    map (\b -> Loop ( rest, b :: acc )) (func a)
        )
        ( list, [] )


{-| Returns a computation that runs `func` on the value in `maybe`, if any, and
produces its result, or `Nothing` without changing the state.
-}
traverseMaybe : (a -> Tracker b) -> Maybe a -> Tracker (Maybe b)
traverseMaybe func maybe =
    case maybe of
        Just a ->
            map Just (func a)

        Nothing ->
            pure Nothing
