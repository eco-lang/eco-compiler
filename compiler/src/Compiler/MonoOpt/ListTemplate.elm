module Compiler.MonoOpt.ListTemplate exposing
    ( Op(..), Info, Templates
    , Facts, factsOf, derive, deriveFrom, empty, lookup, report, blacklist
    )

{-| For some of elm/core's `List` functions, code generation can replace the whole body by one
_template op_, an `eco.list.*` operation that does the work of the function. This module decides
which specializations get one, and collects what each op has to be told.

The functions are those with a constructor in `Op`. A specialization is recognized by the global it
was made from, as `Compiler.MonoOpt.ListCombinators` describes, not by its body. Nothing gets a
template unless the setting `list.chunks` is on.

An op is told two kinds of thing. The first is _slot kinds_, which say how a list element or another
value is held: 1 for an Int, 2 for a Float, 3 for a Char and 0 for a boxed value. The second, for an
op that takes a callback, is the code the callback can only be, if that is known, so that the op can
call it directly. `Compiler.MonoOpt.AbiCloning` proves such facts and leaves them in the graph as
_stamps_. The stamp the graph's `listCallbacks` holds for the specialization is used first. If there
is none, the specialization's body is searched for a stamp on a use of the callback. If neither
gives one, the op applies the callback as a function value.

The templates are decided from facts, not from the graph's nodes (`deriveFrom`). `factsOf` finds the
facts of one node from that node alone, so that they can be kept from an earlier build.

@docs Op, Info, Templates
@docs Facts, factsOf, derive, deriveFrom, empty, lookup, report, blacklist

-}

import Array exposing (Array)
import Compiler.Config as Config
import Compiler.Core.Name exposing (Name)
import Compiler.IR.Mono as Mono exposing (MonoExpr(..))
import Compiler.IR.Mono.Abi as MonoAbi
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.MonoOpt.ListCombinators as ListCombinators
import Dict exposing (Dict)
import Hash


{-| The template op a specialization becomes. Each constructor stands for the elm/core `List`
function of the same name without the `T`.
-}
type Op
    = TMap
    | TIndexedMap
    | TFilter
    | TFilterMap
    | TFoldl
    | TFoldr
    | TAny
    | TAll
    | TLength
    | TReverse
    | TAppend
    | TConcat
    | TTake
    | TDrop


{-| What code generation needs to know to emit the template op of one specialization.

`callee` is the code the callback can only be. It is `Nothing` when that is not known, and for an op
without a callback.

`elemKind` is the slot kind of the elements of the input list, and for `TConcat` of the elements of
the lists inside it.

`resultKind` is the slot kind of the elements of the result for `TMap`, `TIndexedMap` and
`TFilterMap`, and of the accumulator for `TFoldl` and `TFoldr`. It is 0 for the other ops.

-}
type alias Info =
    { op : Op
    , callee : Maybe Mono.CallbackStamp
    , elemKind : Int
    , resultKind : Int
    }


{-| The templates of a graph.

`bySpec` is keyed by SpecId. `counts` is keyed by the name of the `List` function, and holds the
number of templates and, second, how many of those have a `callee`.

-}
type alias Templates =
    { bySpec : Dict Int Info
    , counts : Dict String ( Int, Int )
    }


{-| The table with no templates.
-}
empty : Templates
empty =
    { bySpec = Dict.empty, counts = Dict.empty }


{-| Returns the template for the specialization `specId`, if it has one.
-}
lookup : Int -> Templates -> Maybe Info
lookup specId t =
    Dict.get specId t.bySpec


{-| Returns the names, as `elm/core:List.map`, of the functions whose specializations can get a
template. Inlining must leave them alone, because a body copied into a caller is not replaced by the
op. The list is empty when `list.chunks` is off.
-}
blacklist : Config.EcoConfig -> List String
blacklist cfg =
    if cfg.list.chunks then
        List.map (\n -> "elm/core:List." ++ n)
            [ "map", "indexedMap", "filter", "filterMap", "foldl", "foldr", "any", "all", "length", "reverse", "append", "concat", "take", "drop" ]

    else
        []


{-| Renders the counts as one line: for each op that has templates, `name=n/direct`, where `n` is
the number of templates and `direct` how many of them have a known callback.
-}
report : Templates -> String
report t =
    "[list-template] "
        ++ String.join " "
            (List.map (\( k, ( n, direct ) ) -> k ++ "=" ++ String.fromInt n ++ "/" ++ String.fromInt direct)
                (Dict.toList t.counts)
            )


{-| What the templates need of a function's node: the types of its parameters, the slot kind of the
elements of its result, 0 when that is not a list, and for each parameter that is a function what
the body says of the code it can be. A parameter of another type has no hints.
-}
type alias Facts =
    { params : List Mono.MonoType
    , resultElem : Int
    , hints : List (List Hint)
    }


{-| What one use of a parameter says of the code the parameter can only be. `Applied` is a call of it
with that many arguments. `Passed` is a call that passes it on and has a `callbackStamp`. `Into` is a
call that passes it to a specialization, at those positions, so that the hints of the parameters
there apply.
-}
type Hint
    = Applied Int Mono.CallbackStamp
    | Passed Mono.CallbackStamp
    | Into Mono.SpecId (List Int)


{-| Returns the facts of a node, or `Nothing` when it is not a function or `list.chunks` is off.
-}
factsOf : Config.EcoConfig -> Mono.MonoNode -> Maybe Facts
factsOf cfg node =
    let
        function : Mono.MonoType -> List ( Name, Mono.MonoType ) -> MonoExpr -> Maybe Facts
        function monoType params body =
            Just
                { params = List.map Tuple.second params
                , resultElem = elemKindOf (finalResult monoType)
                , hints =
                    List.map
                        (\( name, t ) ->
                            case t of
                                Mono.MFunction _ _ _ ->
                                    hintsOf name body

                                _ ->
                                    []
                        )
                        params
                }
    in
    if not cfg.list.chunks then
        Nothing

    else
        case node of
            Mono.MonoDefine (MonoClosure closureInfo body _) monoType ->
                function monoType closureInfo.params body

            Mono.MonoTailFunc params body monoType ->
                function monoType params body

            _ ->
                Nothing


{-| Finds the templates of `graph`. There are none when `list.chunks` is off in `cfg`.
-}
derive : Config.EcoConfig -> Mono.MonoGraph -> Templates
derive cfg (Mono.MonoGraph g) =
    deriveFrom cfg g.registry g.listCallbacks (Array.map (Maybe.andThen (factsOf cfg)) g.nodes)


{-| Finds the templates of a graph from its registry, its `listCallbacks` and the facts of its
nodes, by SpecId.
-}
deriveFrom :
    Config.EcoConfig
    -> Mono.SpecializationRegistry
    -> Dict Int Mono.CallbackStamp
    -> Array (Maybe Facts)
    -> Templates
deriveFrom cfg registry listCallbacks facts =
    if not cfg.list.chunks then
        empty

    else
        ListCombinators.recognize registry
            |> Dict.foldl
                (\specId comb acc ->
                    case ( opOf comb, factsAt specId facts ) of
                        ( Just op, Just f ) ->
                            case infoOf facts op (Dict.get specId listCallbacks) f of
                                Just info ->
                                    { bySpec = Dict.insert specId info acc.bySpec
                                    , counts =
                                        Dict.update (opName op)
                                            (\c ->
                                                let
                                                    ( n, d ) =
                                                        Maybe.withDefault ( 0, 0 ) c
                                                in
                                                Just
                                                    ( n + 1
                                                    , if info.callee == Nothing then
                                                        d

                                                      else
                                                        d + 1
                                                    )
                                            )
                                            acc.counts
                                    }

                                Nothing ->
                                    acc

                        _ ->
                            acc
                )
                empty


{-| Returns the facts of a specialization, if it has any.
-}
factsAt : Mono.SpecId -> Array (Maybe Facts) -> Maybe Facts
factsAt specId facts =
    Array.get specId facts |> Maybe.andThen identity


{-| Returns the template op for a recognized `List` function, or `Nothing` when it has none.

The functions with an op must be the ones `blacklist` names.

-}
opOf : ListCombinators.Combinator -> Maybe Op
opOf comb =
    case comb of
        ListCombinators.Map ->
            Just TMap

        ListCombinators.IndexedMap ->
            Just TIndexedMap

        ListCombinators.Filter ->
            Just TFilter

        ListCombinators.FilterMap ->
            Just TFilterMap

        ListCombinators.Foldl ->
            Just TFoldl

        ListCombinators.Foldr ->
            Just TFoldr

        ListCombinators.Any ->
            Just TAny

        ListCombinators.All ->
            Just TAll

        ListCombinators.Length ->
            Just TLength

        ListCombinators.Reverse ->
            Just TReverse

        ListCombinators.Append ->
            Just TAppend

        ListCombinators.Concat ->
            Just TConcat

        ListCombinators.Take ->
            Just TTake

        ListCombinators.Drop ->
            Just TDrop

        _ ->
            Nothing


{-| Returns the name of the `List` function an op stands for.
-}
opName : Op -> String
opName op =
    case op of
        TMap ->
            "map"

        TIndexedMap ->
            "indexedMap"

        TFilter ->
            "filter"

        TFilterMap ->
            "filterMap"

        TFoldl ->
            "foldl"

        TFoldr ->
            "foldr"

        TAny ->
            "any"

        TAll ->
            "all"

        TLength ->
            "length"

        TReverse ->
            "reverse"

        TAppend ->
            "append"

        TConcat ->
            "concat"

        TTake ->
            "take"

        TDrop ->
            "drop"


{-| Returns the `Info` of a specialization of `op`, or `Nothing` when it does not have the parameters
the op takes.

For an op with a callback, the callee is `stamp`, or what `stampOf` finds from the hints of the first
parameter when `stamp` is `Nothing`.

-}
infoOf : Array (Maybe Facts) -> Op -> Maybe Mono.CallbackStamp -> Facts -> Maybe Info
infoOf facts op stamp f =
    let
        callbackInfo : Int -> Mono.MonoType -> Int -> Maybe Info
        callbackInfo arity listTy resultKind =
            Just
                { op = op
                , callee =
                    case stamp of
                        Just _ ->
                            stamp

                        Nothing ->
                            List.head f.hints |> Maybe.andThen (stampOf facts 2 arity)
                , elemKind = elemKindOf listTy
                , resultKind = resultKind
                }

        copyInfo : Mono.MonoType -> Maybe Info
        copyInfo listTy =
            Just { op = op, callee = Nothing, elemKind = elemKindOf listTy, resultKind = 0 }
    in
    case ( op, f.params ) of
        ( TMap, [ _, xs ] ) ->
            callbackInfo 1 xs f.resultElem

        ( TIndexedMap, [ _, xs ] ) ->
            callbackInfo 2 xs f.resultElem

        ( TFilter, [ _, xs ] ) ->
            callbackInfo 1 xs 0

        ( TFilterMap, [ _, xs ] ) ->
            callbackInfo 1 xs f.resultElem

        ( TFoldl, [ _, acc, xs ] ) ->
            callbackInfo 2 xs (kindOf acc)

        ( TFoldr, [ _, acc, xs ] ) ->
            callbackInfo 2 xs (kindOf acc)

        ( TAny, [ _, xs ] ) ->
            callbackInfo 1 xs 0

        ( TAll, [ _, xs ] ) ->
            callbackInfo 1 xs 0

        ( TLength, [ xs ] ) ->
            copyInfo xs

        ( TReverse, [ xs ] ) ->
            copyInfo xs

        ( TAppend, [ xs, _ ] ) ->
            copyInfo xs

        ( TConcat, [ xss ] ) ->
            case xss of
                Mono.MList inner ->
                    copyInfo (Hash.value inner)

                _ ->
                    Nothing

        ( TTake, [ _, xs ] ) ->
            copyInfo xs

        ( TDrop, [ _, xs ] ) ->
            copyInfo xs

        _ ->
            Nothing


{-| Returns the result of a function type after all its stages, or the type itself when it is not a
function.
-}
finalResult : Mono.MonoType -> Mono.MonoType
finalResult t =
    case t of
        Mono.MFunction _ _ r ->
            finalResult (Hash.value r)

        _ ->
            t


{-| Returns the slot kind of a value of the given type, as `Compiler.IR.Mono.Abi.slotKind` does.
-}
kindOf : Mono.MonoType -> Int
kindOf =
    MonoAbi.slotKind


{-| Returns the slot kind of the elements of the list type `t`, or 0 when `t` is not a list.
-}
elemKindOf : Mono.MonoType -> Int
elemKindOf t =
    case t of
        Mono.MList e ->
            kindOf (Hash.value e)

        _ ->
            0


{-| Returns the hints about the local function `fName` in `root`, in the order of the calls, a call
before the calls inside it.

An application is a hint when it is stamped with the one closure it can reach and is not a partial
application.

-}
hintsOf : Name -> MonoExpr -> List Hint
hintsOf fName root =
    let
        isF : MonoExpr -> Bool
        isF e =
            case e of
                MonoVarLocal n _ ->
                    n == fName

                _ ->
                    False

        applied : MonoExpr -> List MonoExpr -> Mono.CallInfo -> List Hint -> List Hint
        applied func args ci acc =
            case ( ci.fastEvaluator, ci.captureAbi ) of
                ( Just lambdaId, Just abi ) ->
                    if isF func && ci.fastPapPrefix == Nothing && List.length args == List.length abi.paramTypes then
                        Applied (List.length args) (Mono.CallbackLambda lambdaId ci.fastEvaluatorSpec abi.captureTypes) :: acc

                    else
                        acc

                _ ->
                    acc

        passed : MonoExpr -> List MonoExpr -> Mono.CallInfo -> List Hint -> List Hint
        passed func args ci acc =
            case List.filter (\( _, arg ) -> isF arg) (List.indexedMap Tuple.pair args) of
                [] ->
                    acc

                positions ->
                    let
                        stamped : List Hint
                        stamped =
                            case ci.callbackStamp of
                                Just stamp ->
                                    Passed stamp :: acc

                                Nothing ->
                                    acc
                    in
                    case func of
                        MonoVarGlobal _ specId _ ->
                            Into specId (List.map Tuple.first positions) :: stamped

                        _ ->
                            stamped

        -- The hints found so far, the last first.
        go : List Hint -> MonoExpr -> List Hint
        go acc expr =
            List.foldl (\child a -> go a child)
                (case expr of
                    MonoCall _ func args _ ci ->
                        passed func args ci (applied func args ci acc)

                    _ ->
                        acc
                )
                (Traverse.childrenOf expr)
    in
    List.reverse (go [] root)


{-| Returns the code that a parameter with these hints can only be, when it is applied to `arity`
arguments, from the first hint that says so, or `Nothing`. It follows at most `depth` `Into` hints,
one after the other.
-}
stampOf : Array (Maybe Facts) -> Int -> Int -> List Hint -> Maybe Mono.CallbackStamp
stampOf facts depth arity hints =
    let
        fromHint : Hint -> Maybe Mono.CallbackStamp
        fromHint hint =
            case hint of
                Applied argCount stamp ->
                    if argCount == arity then
                        Just stamp

                    else
                        Nothing

                Passed stamp ->
                    Just stamp

                Into specId positions ->
                    if depth <= 0 then
                        Nothing

                    else
                        factsAt specId facts
                            |> Maybe.andThen
                                (\f ->
                                    firstJust
                                        (\i -> List.head (List.drop i f.hints) |> Maybe.andThen (stampOf facts (depth - 1) arity))
                                        positions
                                )
    in
    firstJust fromHint hints


{-| Returns the first `Just` that `f` gives for one of the items, not calling it after that.
-}
firstJust : (a -> Maybe b) -> List a -> Maybe b
firstJust f items =
    case items of
        [] ->
            Nothing

        item :: rest ->
            case f item of
                Just x ->
                    Just x

                Nothing ->
                    firstJust f rest
