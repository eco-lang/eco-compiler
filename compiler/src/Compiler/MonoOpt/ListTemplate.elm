module Compiler.MonoOpt.ListTemplate exposing
    ( Op(..), Info, Templates
    , derive, empty, lookup, report, blacklist
    )

{-| Decides which specializations of elm/core's `List` functions code generation emits as one
`eco.list.*` template op (plans/eco-span-05-list.md D6), and what each op needs: the slot kinds of its
inputs and result, and, for an op with a callback, the code the callback can only be.

A specialization is recognized by origin (`ListCombinators`): the global it was made from is one of the
twelve functions below in module `List` of elm/core. Nothing is recognized unless `list.chunks` is on (the
templates build chunked lists, D8). Callback order is free except for folds (SPAN_014), so no callback is
checked for `Debug`; the `List.map` licence of plans/list-map-mlir-template.md is gone.

The callback is named by a stamp `Compiler.MonoOpt.AbiCloning` left in the specialization's body: on a call
that applies the callback parameter to the template's number of arguments, on a call of a kernel template
that receives it (`List.map2` in `indexedMap`), or, one level down, in an elm/core helper the callback is
passed to (`foldrHelper` in `foldr`, `maybeCons` in `filterMap`). With no stamp the op applies the closure.

@docs Op, Info, Templates
@docs derive, empty, lookup, report, blacklist

-}

import Array exposing (Array)
import Compiler.Config as Config
import Compiler.Core.Name exposing (Name)
import Compiler.IR.Mono as Mono exposing (MonoExpr(..))
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.MonoOpt.ListCombinators as ListCombinators
import Dict exposing (Dict)
import Hash


{-| The template op a specialization becomes.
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


{-| What code generation needs for one specialization: the op; the callback's code, when a stamp names it;
the slot kind of the input list's elements (for a copying op, of the lists it copies); and the slot kind of
the callback's result, or of a fold's accumulator, or of `filterMap`'s payload (0 for the others).
-}
type alias Info =
    { op : Op
    , callee : Maybe Mono.CallbackStamp
    , elemKind : Int
    , resultKind : Int
    }


{-| The templates of a graph, by spec id, with how many were found per op.
-}
type alias Templates =
    { bySpec : Dict Int Info
    , counts : Dict String ( Int, Int )
    }


{-| No templates.
-}
empty : Templates
empty =
    { bySpec = Dict.empty, counts = Dict.empty }


{-| The template for `specId`, if it has one.
-}
lookup : Int -> Templates -> Maybe Info
lookup specId t =
    Dict.get specId t.bySpec


{-| The elm/core functions whose specializations the templates replace, which inlining must leave alone
(CGEN_071(a)): a body pasted into a caller would escape the replacement. Empty when `list.chunks` is off.
-}
blacklist : Config.EcoConfig -> List String
blacklist cfg =
    if cfg.list.chunks then
        List.map (\n -> "elm/core:List." ++ n)
            [ "map", "indexedMap", "filter", "filterMap", "foldl", "foldr", "any", "all", "length", "reverse", "append", "concat", "take", "drop" ]

    else
        []


{-| A one-line census: per op, the specializations made templates and how many of them call the callback
directly.
-}
report : Templates -> String
report t =
    "[list-template] "
        ++ String.join " "
            (List.map (\( k, ( n, direct ) ) -> k ++ "=" ++ String.fromInt n ++ "/" ++ String.fromInt direct)
                (Dict.toList t.counts)
            )


{-| The templates of `graph` under `cfg`.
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


{-| The parameters and body of a specialization's node, when it is a function.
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


{-| The `Info` of a specialization of `op`, or `Nothing` when its parameters are not the shape the op takes.
Its callee is `stamp`, what AbiCloning proved from the callback parameter's type (`listCallbacks`), or
failing that what `findStamp` finds in the body.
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


{-| The result of a function type after all its stages.
-}
finalResult : Mono.MonoType -> Mono.MonoType
finalResult t =
    case t of
        Mono.MFunction _ _ r ->
            finalResult (Hash.value r)

        _ ->
            t


{-| The slot kind of a value of type `t`: 1 Int (and a `number` variable), 2 Float, 3 Char, 0 anything
else (REP_HEAP_002).
-}
kindOf : Mono.MonoType -> Int
kindOf t =
    case t of
        Mono.MInt ->
            1

        Mono.MFloat ->
            2

        Mono.MChar ->
            3

        Mono.MVar _ Mono.CNumber ->
            1

        _ ->
            0


{-| The slot kind of the elements of the list type `t`, 0 when `t` is not a list.
-}
elemKindOf : Mono.MonoType -> Int
elemKindOf t =
    case t of
        Mono.MList e ->
            kindOf (Hash.value e)

        _ ->
            0


{-| The code the local function `fName` can only be, from the first usable stamp in `root`: a call that
applies `fName` to `arity` arguments with a lambda stamp and no partial-application prefix; a kernel
template call that receives `fName` (its `callbackStamp`); or, `depth` levels down, the same in a global
specialization `fName` is passed to, under that specialization's parameter name.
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
