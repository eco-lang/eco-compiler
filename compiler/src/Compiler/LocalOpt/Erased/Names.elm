module Compiler.LocalOpt.Erased.Names exposing
    ( Tracker
    , run, runWith, Env, emptyEnv, isWideIntAtInt
    , generate
    , registerGlobal, registerKernel, registerCtor, registerDebug
    , registerField, registerFieldDict, registerFieldList
    , pure, map, andThen, traverse, traverseMaybe, mapTraverse
    )

{-| Lowering a definition to the erased optimized form has to record, alongside
the expression it builds, what that expression refers to, and this module is
the bookkeeping that does so.

A `Tracker` is a computation that produces a value while carrying three pieces
of state from one step to the next:

  - The _dependency set_: the globals, constructors, kernel modules and `Debug`
    functions registered as used.
  - The _field counts_: for each record field name, how many times it was
    registered.
  - A counter from which fresh temporary names are made.

A computation also reads an environment it cannot change (`Env`), which says
which integer literals with a `Can.WideInt` are used at type `Int`.

`run` and `runWith` start a computation with an empty dependency set, empty field
counts and a counter of 0, and return the first two with the result. `runWith` is
also given the environment. Since the counter starts again each time, a generated
name is unique only within one run.

The `register*` functions add to the dependency set and the field counts, and
`generate` moves the counter on. `pure`, `map`, `andThen`, `traverse`,
`traverseMaybe` and `mapTraverse` build and combine computations, passing the
state on in order.


# Core Type

@docs Tracker


# Running

@docs run, runWith, Env, emptyEnv, isWideIntAtInt


# Name Generation

@docs generate


# Dependency Registration

@docs registerGlobal, registerKernel, registerCtor, registerDebug
@docs registerField, registerFieldDict, registerFieldList


# Monad Operations

@docs pure, map, andThen, traverse, traverseMaybe, mapTraverse

-}

import Compiler.Core.Annotation as A
import Compiler.Core.Index as Index
import Compiler.Core.Name as Name exposing (Name)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Optimized as Opt
import Control.Loop exposing (Step(..))
import Data.Map as DataMap
import Data.Set as EverySet exposing (EverySet)
import Dict exposing (Dict)



-- ====== CORE TYPE ======


{-| A computation that produces an `a` while adding to a dependency set and
field counts and drawing fresh names, as the module docstring describes.
Outside this module, one is made with the functions here, and `run` or `runWith`
gives its result.
-}
type Tracker a
    = Tracker
        (Env
         -> Int
         -> EverySet String Opt.Global
         -> Dict Name Int
         -> TResult a
        )


{-| The state left by a computation, together with the value it produced.
-}
type TResult a
    = TResult TResultProps a


{-| The three pieces of state: the next name index, the dependency set and the
field counts.
-}
type alias TResultProps =
    { uid : Int
    , deps : EverySet String Opt.Global
    , fields : Dict Name Int
    }


{-| Builds a `TResult` from the three pieces of state and the value.
-}
tResult : Int -> EverySet String Opt.Global -> Dict Name Int -> a -> TResult a
tResult uid deps fields value =
    TResult { uid = uid, deps = deps, fields = fields } value



-- ====== RUNNING ======


{-| Runs a computation from an empty dependency set, empty field counts and a
name counter of 0, and returns the dependency set, the field counts and the
value it produced.
-}
run : Tracker a -> ( EverySet String Opt.Global, Dict Name Int, a )
run =
    runWith emptyEnv


{-| Runs a computation as `run` does, with `env` as its environment.
-}
runWith : Env -> Tracker a -> ( EverySet String Opt.Global, Dict Name Int, a )
runWith env (Tracker k) =
    case k env 0 EverySet.empty Dict.empty of
        TResult props value ->
            ( props.deps, props.fields, value )



-- ====== ENVIRONMENT ======


{-| What a computation may read but not change.

`wideIntsAtInt` holds the node ids of the integer literals with a `Can.WideInt`
that are used at type `Int`, as opposed to `Float` or an open number type.

-}
type alias Env =
    { wideIntsAtInt : EverySet Int Int
    }


{-| The environment `run` uses, which lists no literal as used at type `Int`.
-}
emptyEnv : Env
emptyEnv =
    { wideIntsAtInt = EverySet.empty }


{-| Returns a computation that tells whether the environment lists the integer
literal with node id `id` as used at type `Int`. It leaves the state unchanged.
-}
isWideIntAtInt : Int -> Tracker Bool
isWideIntAtInt id =
    Tracker <|
        \env uid deps fields ->
            tResult uid deps fields (EverySet.member (\i -> i) id env.wideIntsAtInt)



-- ====== NAME GENERATION ======


{-| A computation that produces a fresh temporary name: `_v0`, `_v1` and so on, in
order, within one run.

The counter restarts with each run, so the same name can be produced in two
runs. None can clash with a name from source, as `Name.fromVarIndex` describes.

-}
generate : Tracker Name
generate =
    Tracker <|
        \_ uid deps fields ->
            tResult (uid + 1) deps fields (Name.fromVarIndex uid)



-- ====== DEPENDENCY REGISTRATION ======


{-| Adds a dependency on a kernel module and returns `value` unchanged.

The module is given by its kernel prefix (`Elm` or `Eco`) and home, and the
dependency is the global `Opt.toKernelGlobal` makes from them.

-}
registerKernel : Name -> Name -> a -> Tracker a
registerKernel kernelPrefix home value =
    Tracker <|
        \_ uid deps fields ->
            tResult uid (EverySet.insert Opt.toComparableGlobal (Opt.toKernelGlobal kernelPrefix home) deps) fields value


{-| Adds a dependency on the global `name` of module `home` and returns a
`VarGlobal` reference to it.
-}
registerGlobal : A.Region -> ModuleName.Canonical -> Name -> Tracker Opt.Expr
registerGlobal region home name =
    Tracker <|
        \_ uid deps fields ->
            let
                global : Opt.Global
                global =
                    Opt.Global home name
            in
            tResult uid (EverySet.insert Opt.toComparableGlobal global deps) fields (Opt.VarGlobal region global)


{-| Adds a dependency on `Debug.name` and returns a `VarDebug` reference to it.

`home` is the module the reference appears in, not `Debug`, and is carried in
the `VarDebug`. The `VarDebug` is built with no unhandled-value name.

-}
registerDebug : Name -> ModuleName.Canonical -> A.Region -> Tracker Opt.Expr
registerDebug name home region =
    Tracker <|
        \_ uid deps fields ->
            let
                global : Opt.Global
                global =
                    Opt.Global ModuleName.debug name
            in
            tResult uid (EverySet.insert Opt.toComparableGlobal global deps) fields (Opt.VarDebug region name home Nothing)


{-| Adds a dependency on the constructor `name` of module `home` and returns a
reference to it, shaped by the constructor options of its type.

For `Normal`, the reference is a `VarGlobal`. For `Enum`, it is a `VarEnum`
carrying `index`, except that `True` and `False` of `Basics` become `Bool`
literals; the dependency is added for them too. For `Unbox`, it is a `VarBox`,
and a dependency on `Basics.identity` is added as well.

-}
registerCtor : A.Region -> ModuleName.Canonical -> A.Located Name -> Index.ZeroBased -> Can.CtorOpts -> Tracker Opt.Expr
registerCtor region home (A.At _ name) index opts =
    Tracker <|
        \_ uid deps fields ->
            let
                global : Opt.Global
                global =
                    Opt.Global home name

                newDeps : EverySet String Opt.Global
                newDeps =
                    EverySet.insert Opt.toComparableGlobal global deps
            in
            case opts of
                Can.Normal ->
                    tResult uid newDeps fields (Opt.VarGlobal region global)

                Can.Enum ->
                    tResult uid newDeps fields <|
                        case name of
                            "True" ->
                                if home == ModuleName.basics then
                                    Opt.Bool region True

                                else
                                    Opt.VarEnum region global index

                            "False" ->
                                if home == ModuleName.basics then
                                    Opt.Bool region False

                                else
                                    Opt.VarEnum region global index

                            _ ->
                                Opt.VarEnum region global index

                Can.Unbox ->
                    tResult uid (EverySet.insert Opt.toComparableGlobal identity newDeps) fields (Opt.VarBox region global)


{-| The global `Basics.identity`.
-}
identity : Opt.Global
identity =
    Opt.Global ModuleName.basics Name.identity_


{-| Adds 1 to the count of field `name` and returns `value` unchanged.
-}
registerField : Name -> a -> Tracker a
registerField name value =
    Tracker <|
        \_ uid d fields ->
            tResult uid d (insertWith (+) name 1 fields) value


{-| Adds 1 to the count of each field named by a key of `newFields`, whose
values are ignored, and returns `value` unchanged.
-}
registerFieldDict : Dict Name v -> a -> Tracker a
registerFieldDict newFields value =
    Tracker <|
        \_ uid d fields ->
            tResult uid
                d
                (unionWith (+) fields (Dict.map (\_ _ -> 1) newFields))
                value


{-| Adds 1 to the count of each field in `names`, once per occurrence, and
returns `value` unchanged.
-}
registerFieldList : List Name -> a -> Tracker a
registerFieldList names value =
    Tracker <|
        \_ uid deps fields ->
            tResult uid deps (List.foldr addOne fields names) value


{-| Adds 1 to the count of field `name`.
-}
addOne : Name -> Dict Name Int -> Dict Name Int
addOne name fields =
    insertWith (+) name 1 fields


{-| Inserts `v` at `k`, or, where `k` already holds a value, replaces it with
`f v` applied to that value.
-}
insertWith : (a -> a -> a) -> comparable -> a -> Dict comparable a -> Dict comparable a
insertWith f k v =
    Dict.update k (Maybe.map (f v) >> Maybe.withDefault v >> Just)


{-| Returns every entry of `a` and `b`, combining the two values with `f` where
both hold a key.
-}
unionWith : (a -> a -> a) -> Dict comparable a -> Dict comparable a -> Dict comparable a
unionWith f a b =
    Dict.merge Dict.insert (\k va vb acc -> Dict.insert k (f va vb) acc) Dict.insert a b Dict.empty



-- ====== MONAD OPERATIONS ======


{-| Returns the computation that runs the given one and applies `func` to its value.
-}
map : (a -> b) -> Tracker a -> Tracker b
map func (Tracker kv) =
    Tracker <|
        \env n d f ->
            case kv env n d f of
                TResult props value ->
                    tResult props.uid props.deps props.fields (func value)


{-| Returns a computation that produces `value` and leaves the state unchanged.
-}
pure : a -> Tracker a
pure value =
    Tracker (\_ n d f -> tResult n d f value)


{-| Returns the computation that runs the given one, passes its value to
`callback`, and runs the computation `callback` returns on the state the first
left.
-}
andThen : (a -> Tracker b) -> Tracker a -> Tracker b
andThen callback (Tracker k) =
    Tracker <|
        \env n d f ->
            case k env n d f of
                TResult props a ->
                    case callback a of
                        Tracker kb ->
                            kb env props.uid props.deps props.fields


{-| Returns a computation that runs `callback` from `loopState`, again on each
`Loop` state it produces, until it produces `Done`, whose value is the result.
-}
loop : (state -> Tracker (Step state a)) -> state -> Tracker a
loop callback loopState =
    Tracker
        (\env n d f ->
            loopHelper callback loopState env n d f
        )


{-| Runs the loop of `loop` on the given state. It calls itself in tail
position, so a long loop does not grow the stack.
-}
loopHelper :
    (state -> Tracker (Step state a))
    -> state
    -> Env
    -> Int
    -> EverySet String Opt.Global
    -> Dict Name Int
    -> TResult a
loopHelper callback loopState env n d f =
    case callback loopState of
        Tracker k ->
            case k env n d f of
                TResult props (Loop newState) ->
                    loopHelper callback newState env props.uid props.deps props.fields

                TResult props (Done a) ->
                    TResult props a


{-| Returns a computation that runs `func` on each element of `list`, first to
last, and produces the list of their values in the same order.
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


{-| Returns a computation that runs `func` on each value of `dict`, in ascending
order of the projected keys, and produces a dictionary of the results under the
same keys. `toComparable` is the key projection the new dictionary is built with.
-}
mapTraverse : (k -> comparable) -> (a -> Tracker b) -> DataMap.Dict comparable k a -> Tracker (DataMap.Dict comparable k b)
mapTraverse toComparable func dict =
    loop
        (\( pairs, acc ) ->
            case pairs of
                [] ->
                    pure (Done acc)

                ( k, a ) :: rest ->
                    map (\b -> Loop ( rest, DataMap.insert toComparable k b acc )) (func a)
        )
        ( DataMap.toList dict, DataMap.empty )
