module Compiler.MonoOpt.ListTemplate exposing
    ( Op(..), Info, Templates
    , derive, empty, lookup, report, blacklist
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

@docs Op, Info, Templates
@docs derive, empty, lookup, report, blacklist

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


{-| Finds the templates of `graph`. There are none when `list.chunks` is off in `cfg`.
-}
derive : Config.EcoConfig -> Mono.MonoGraph -> Templates
derive cfg graph =
    if not cfg.list.chunks then
        empty

    else
        let
            (Mono.MonoGraph g) =
                graph
        in
        ListCombinators.recognize graph
            |> Dict.foldl
                (\specId comb acc ->
                    case ( opOf comb, Array.get specId g.nodes ) of
                        ( Just op, Just (Just node) ) ->
                            case infoOf g.nodes op (Dict.get specId g.listCallbacks) node of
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


{-| Returns the parameters and body of a `MonoDefine` that holds a function literal or of a
`MonoTailFunc`, and `Nothing` for any other node.
-}
paramsAndBody : Mono.MonoNode -> Maybe ( List ( Name, Mono.MonoType ), MonoExpr )
paramsAndBody node =
    case node of
        Mono.MonoDefine (MonoClosure closureInfo body _) _ ->
            Just ( closureInfo.params, body )

        Mono.MonoTailFunc params body _ ->
            Just ( params, body )

        _ ->
            Nothing


{-| Returns the `Info` of a specialization of `op`, or `Nothing` when its node is not a function or
does not have the parameters the op takes.

For an op with a callback, the callee is `stamp`, or what `findStamp` finds in the body when `stamp`
is `Nothing`.

-}
infoOf : Array (Maybe Mono.MonoNode) -> Op -> Maybe Mono.CallbackStamp -> Mono.MonoNode -> Maybe Info
infoOf nodes op stamp node =
    case paramsAndBody node of
        Nothing ->
            Nothing

        Just ( params, body ) ->
            let
                callbackInfo arity listTy resultKind =
                    case params of
                        ( fName, _ ) :: _ ->
                            Just
                                { op = op
                                , callee =
                                    case stamp of
                                        Just _ ->
                                            stamp

                                        Nothing ->
                                            findStamp nodes 2 fName arity body
                                , elemKind = elemKindOf listTy
                                , resultKind = resultKind
                                }

                        [] ->
                            Nothing

                copyInfo listTy =
                    Just { op = op, callee = Nothing, elemKind = elemKindOf listTy, resultKind = 0 }

                resultElem =
                    case node of
                        Mono.MonoDefine _ t ->
                            elemKindOf (finalResult t)

                        Mono.MonoTailFunc _ _ t ->
                            elemKindOf (finalResult t)

                        _ ->
                            0
            in
            case ( op, params ) of
                ( TMap, [ _, ( _, xs ) ] ) ->
                    callbackInfo 1 xs resultElem

                ( TIndexedMap, [ _, ( _, xs ) ] ) ->
                    callbackInfo 2 xs resultElem

                ( TFilter, [ _, ( _, xs ) ] ) ->
                    callbackInfo 1 xs 0

                ( TFilterMap, [ _, ( _, xs ) ] ) ->
                    callbackInfo 1 xs resultElem

                ( TFoldl, [ _, ( _, acc ), ( _, xs ) ] ) ->
                    callbackInfo 2 xs (kindOf acc)

                ( TFoldr, [ _, ( _, acc ), ( _, xs ) ] ) ->
                    callbackInfo 2 xs (kindOf acc)

                ( TAny, [ _, ( _, xs ) ] ) ->
                    callbackInfo 1 xs 0

                ( TAll, [ _, ( _, xs ) ] ) ->
                    callbackInfo 1 xs 0

                ( TLength, [ ( _, xs ) ] ) ->
                    copyInfo xs

                ( TReverse, [ ( _, xs ) ] ) ->
                    copyInfo xs

                ( TAppend, [ ( _, xs ), _ ] ) ->
                    copyInfo xs

                ( TConcat, [ ( _, xss ) ] ) ->
                    case xss of
                        Mono.MList inner ->
                            copyInfo (Hash.value inner)

                        _ ->
                            Nothing

                ( TTake, [ _, ( _, xs ) ] ) ->
                    copyInfo xs

                ( TDrop, [ _, ( _, xs ) ] ) ->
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


{-| Returns the code that the local function `fName` can only be, from the first usable stamp found
in `root`, or `Nothing`.

Three kinds of call give a stamp. The first applies `fName` itself to `arity` arguments, and is
stamped with the one closure it can reach; a partial application is not accepted. The second passes
`fName` to a function and has a `callbackStamp`. The third passes `fName` to a global: that global's
body is searched in the same way for the parameter that receives it. The search goes through at most
`depth` such calls, one inside the other.

-}
findStamp : Array (Maybe Mono.MonoNode) -> Int -> Name -> Int -> MonoExpr -> Maybe Mono.CallbackStamp
findStamp nodes depth fName arity root =
    let
        isF e =
            case e of
                MonoVarLocal n _ ->
                    n == fName

                _ ->
                    False

        direct func args ci =
            case ( func, ci.fastEvaluator, ci.captureAbi ) of
                ( MonoVarLocal n _, Just lambdaId, Just abi ) ->
                    if n == fName && ci.fastPapPrefix == Nothing && List.length args == arity && List.length abi.paramTypes == arity then
                        Just (Mono.CallbackLambda lambdaId ci.fastEvaluatorSpec abi.captureTypes)

                    else
                        Nothing

                _ ->
                    Nothing

        viaKernel args ci =
            if List.any isF args then
                ci.callbackStamp

            else
                Nothing

        viaGlobal func args =
            if depth <= 0 then
                Nothing

            else
                case func of
                    MonoVarGlobal _ specId _ ->
                        case Array.get specId nodes of
                            Just (Just node) ->
                                case paramsAndBody node of
                                    Just ( params, body ) ->
                                        List.map2 Tuple.pair args params
                                            |> List.filterMap
                                                (\( a, ( pName, _ ) ) ->
                                                    if isF a then
                                                        findStamp nodes (depth - 1) pName arity body

                                                    else
                                                        Nothing
                                                )
                                            |> List.head

                                    Nothing ->
                                        Nothing

                            _ ->
                                Nothing

                    _ ->
                        Nothing

        go found expr =
            case found of
                Just _ ->
                    found

                Nothing ->
                    case expr of
                        MonoCall _ func args _ ci ->
                            case firstJust [ \() -> direct func args ci, \() -> viaKernel args ci, \() -> viaGlobal func args ] of
                                Just s ->
                                    Just s

                                Nothing ->
                                    List.foldl (\c acc -> go acc c) Nothing (Traverse.childrenOf expr)

                        _ ->
                            List.foldl (\c acc -> go acc c) Nothing (Traverse.childrenOf expr)
    in
    go Nothing root


{-| Returns the first `Just` the functions give, calling none after it.
-}
firstJust : List (() -> Maybe a) -> Maybe a
firstJust fs =
    case fs of
        [] ->
            Nothing

        f :: rest ->
            case f () of
                Just x ->
                    Just x

                Nothing ->
                    firstJust rest
