module Compiler.MonoOpt.ListTemplate exposing
    ( Op(..), Info, opName
    , Row, Hint(..), rowOf, Tables, templates, blacklist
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

The templates are decided from a row for each function, not from the graph's nodes (`templates`). `rowOf`
finds the row of one node from that node alone. It can be kept from an earlier build, under the
symbol of its specialization, with the symbols of other specializations in place of their SpecIds and the
symbols of closures in place of their numbers.

@docs Op, Info, opName
@docs Row, Hint, rowOf, Tables, templates, blacklist

-}

import Compiler.Config as Config
import Compiler.Core.Name exposing (Name)
import Compiler.IR.Mono as Mono exposing (MonoExpr(..))
import Compiler.IR.Mono.Abi as MonoAbi
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.MonoOpt.ListCombinators as ListCombinators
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


{-| What the templates need of a function's node: the types of its parameters, the slot kind of the
elements of its result, 0 when that is not a list, and for each parameter that is a function what
the body says of the code it can be. A parameter of another type has no hints.
-}
type alias Row =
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


{-| Returns the row of a node, or `Nothing` when it is not a function or `list.chunks` is off.
-}
rowOf : Config.EcoConfig -> Mono.MonoNode -> Maybe Row
rowOf cfg node =
    let
        function : Mono.MonoType -> List ( Name, Mono.MonoType ) -> MonoExpr -> Maybe Row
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


{-| What a template is decided from: the global of each specialization, the stamp that
`Compiler.MonoOpt.AbiCloning` left for its callback, and the rows of the nodes.
-}
type alias Tables =
    { globals : Reads.SpecTable Mono.Global
    , stamps : Reads.SpecTable Mono.CallbackStamp
    , rows : Reads.SpecTable Row
    }


{-| Returns the template of each specialization that has a row and gets one. The answer for one is made from
its own entries in the tables and, for a callback without a stamp, from the rows of the specializations that it
passes the callback to and of those that these pass it to. Where one of these is not loaded, the template is
not either.
-}
templates : Tables -> Reads.SpecTable Info
templates tables =
    Reads.derive (templateOf tables) tables.rows


templateOf : Tables -> Mono.SpecId -> Row -> Reads.Read Info
templateOf tables specId row =
    case Reads.ofSpec specId tables.globals of
        Reads.Known global ->
            case ListCombinators.ofGlobal global |> Maybe.andThen opOf of
                Just op ->
                    infoOf tables op specId row

                Nothing ->
                    Reads.Absent

        Reads.Absent ->
            Reads.Absent

        Reads.NotLoaded miss ->
            Reads.NotLoaded miss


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


{-| Returns the `Info` of the specialization `specId` of `op`, which has the row `f`. It is absent when the
specialization does not have the parameters the op takes.

For an op with a callback, the callee is the stamp of the specialization, or, when it has none, what `stampOf`
finds from the hints of the first parameter.

-}
infoOf : Tables -> Op -> Mono.SpecId -> Row -> Reads.Read Info
infoOf tables op specId f =
    let
        callbackInfo : Int -> Mono.MonoType -> Int -> Reads.Read Info
        callbackInfo arity listTy resultKind =
            let
                info : Maybe Mono.CallbackStamp -> Info
                info callee =
                    { op = op, callee = callee, elemKind = elemKindOf listTy, resultKind = resultKind }

                stamp : Reads.Read Mono.CallbackStamp
                stamp =
                    case Reads.ofSpec specId tables.stamps of
                        Reads.Known known ->
                            Reads.Known known

                        Reads.Absent ->
                            stampOf tables.rows 2 arity (Maybe.withDefault [] (List.head f.hints))

                        Reads.NotLoaded miss ->
                            Reads.NotLoaded miss
            in
            case stamp of
                Reads.Known callee ->
                    Reads.Known (info (Just callee))

                Reads.Absent ->
                    Reads.Known (info Nothing)

                Reads.NotLoaded miss ->
                    Reads.NotLoaded miss

        copyInfo : Mono.MonoType -> Reads.Read Info
        copyInfo listTy =
            Reads.Known { op = op, callee = Nothing, elemKind = elemKindOf listTy, resultKind = 0 }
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
                    Reads.Absent

        ( TTake, [ _, xs ] ) ->
            copyInfo xs

        ( TDrop, [ _, xs ] ) ->
            copyInfo xs

        _ ->
            Reads.Absent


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
arguments, from the first hint that says so. It follows at most `depth` `Into` hints,
one after the other.
-}
stampOf : Reads.SpecTable Row -> Int -> Int -> List Hint -> Reads.Read Mono.CallbackStamp
stampOf rows depth arity hints =
    let
        fromHint : Hint -> Reads.Read Mono.CallbackStamp
        fromHint hint =
            case hint of
                Applied argCount stamp ->
                    if argCount == arity then
                        Reads.Known stamp

                    else
                        Reads.Absent

                Passed stamp ->
                    Reads.Known stamp

                Into specId positions ->
                    if depth <= 0 then
                        Reads.Absent

                    else
                        case Reads.ofSpec specId rows of
                            Reads.Known row ->
                                firstKnown (\i -> stampOf rows (depth - 1) arity (Maybe.withDefault [] (List.head (List.drop i row.hints)))) positions

                            Reads.Absent ->
                                Reads.Absent

                            Reads.NotLoaded miss ->
                                Reads.NotLoaded miss
    in
    firstKnown fromHint hints


{-| Returns the first `Known` that `f` gives for one of the items, not calling it after that. When something is not
loaded for an item before that one, the answer is that, since the item could have been the first.
-}
firstKnown : (a -> Reads.Read b) -> List a -> Reads.Read b
firstKnown f items =
    case items of
        [] ->
            Reads.Absent

        item :: rest ->
            case f item of
                Reads.Known x ->
                    Reads.Known x

                Reads.Absent ->
                    firstKnown f rest

                Reads.NotLoaded miss ->
                    case firstKnown f rest of
                        Reads.Known _ ->
                            Reads.NotLoaded miss

                        Reads.Absent ->
                            Reads.NotLoaded miss

                        Reads.NotLoaded other ->
                            Reads.NotLoaded (Reads.both miss other)
