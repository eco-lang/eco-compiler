module Compiler.Monomorphize.DynamicTypes exposing (run, findFunction, typeName)

{-| Gives eco/system's Dynamic kernels the types they are used at, and rejects the
uses that cannot be supported (plans/dynamic.md, step 4).

`Dynamic.from : a -> Dynamic` and `Dynamic.witness : Witness a` need the id
of `a` in the type table at run time. They reach the kernel through
`Dynamic.Internal`'s wrappers `from v = Eco.Kernel.Dynamic.from v` and
`witnessFor u = Eco.Kernel.Dynamic.witnessFor u`, which monomorphization
specializes per type like any Elm definition, so inside each specialization the
kernel call has a concrete type: its argument's for `from`, its result's
`Witness a` for `witnessFor`. `run` records that type, before wrapper erasure,
in the call's `CallInfo.printType`, which every later pass keeps and compares
(so two calls at different source types are never merged), and code generation
passes its type id to the kernel's `_typed` symbol, as for `Debug.toString`.

It runs right after monomorphization, on pruned and closed types (Prune closes
`number` variables, but not inside `printType`, so the field must be set after
it).

It also rejects a witness of a type a Dynamic value cannot be soundly recovered
at: one containing a function, anywhere, or a type whose values hold functions
(`Visibility.functionBearingTypes`: `Cmd`, `Task`, `Decoder`, ...), since
lambda-set specialization assumes it knows every closure a call site receives
and type ids ignore lambda sets; and one with a type variable nothing fixed,
whose id is shared with every other such variable. `from` accepts every type: a
value only goes into a Dynamic there. The error names each use outside
eco/system that leads to the rejected witness.

`findFunction` and `typeName` are shared with `Compiler.Monomorphize.PortTypes`,
which rejects port and flags types by the same rule.

@docs run, findFunction, typeName

-}

import Array
import Compiler.Core.Annotation as A
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Kernel.Visibility as Visibility
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as Traverse
import Dict exposing (Dict)
import Hash
import Set exposing (Set)
import System.Crash


{-| Returns `graph` with `printType` set on every call of the Dynamic kernels
`from` and `witnessFor`, or `Err` with a `DYNAMIC TYPE` message listing each
rejected witness.
-}
run : Mono.MonoGraph -> Result String Mono.MonoGraph
run (Mono.MonoGraph graph) =
    let
        rewritten =
            Array.map (Maybe.map setPrintTypes) graph.nodes

        reasonsBySpec : Dict Int (List String)
        reasonsBySpec =
            Array.foldl
                (\( specId, maybeNode ) acc ->
                    case maybeNode |> Maybe.andThen nodeExpr of
                        Just e ->
                            case Traverse.foldExpr (checkExpr graph.ctorShapes) [] e of
                                [] ->
                                    acc

                                reasons ->
                                    Dict.insert specId (List.reverse reasons) acc

                        Nothing ->
                            acc
                )
                Dict.empty
                (Array.indexedMap Tuple.pair rewritten)
    in
    if Dict.isEmpty reasonsBySpec then
        Ok (Mono.MonoGraph { graph | nodes = rewritten })

    else
        Err ("DYNAMIC TYPE\n" ++ String.join "\n" (locate graph.registry rewritten reasonsBySpec))



-- RECORDING THE USE TYPE


{-| Returns `node` with `printType` set on its Dynamic kernel calls, and crashes
when a typed Dynamic kernel is referred to other than as a call's callee.
-}
setPrintTypes : Mono.MonoNode -> Mono.MonoNode
setPrintTypes node =
    case nodeExpr node of
        Just e ->
            let
                e1 =
                    Traverse.mapExpr setPrintType e

                ( calls, refs ) =
                    Traverse.foldExpr countTyped ( 0, 0 ) e1
            in
            if refs > calls then
                System.Crash.crash "Compiler.Monomorphize.DynamicTypes: a Dynamic kernel (from, witnessFor) was used other than as a call; it must be called through Dynamic.Internal's eta-expanded wrappers"

            else
                withNodeExpr node e1

        Nothing ->
            node


setPrintType : Mono.MonoExpr -> Maybe Mono.MonoExpr
setPrintType expr =
    case expr of
        Mono.MonoCall region ((Mono.MonoVarKernel _ "Eco" "Dynamic" name _) as callee) args resultType callInfo ->
            case ( name, args ) of
                ( "from", [ arg ] ) ->
                    Just (Mono.MonoCall region callee args resultType { callInfo | printType = Just (Mono.typeOf arg) })

                ( "witnessFor", _ ) ->
                    case resultType of
                        Mono.MCustom _ "Witness" [ witnessed ] ->
                            Just (Mono.MonoCall region callee args resultType { callInfo | printType = Just (Hash.value witnessed) })

                        _ ->
                            System.Crash.crash "Compiler.Monomorphize.DynamicTypes: Dynamic.witnessFor's result is not a Witness"

                _ ->
                    Nothing

        _ ->
            Nothing


countTyped : Mono.MonoExpr -> ( Int, Int ) -> ( Int, Int )
countTyped expr ( calls, refs ) =
    case expr of
        Mono.MonoCall _ (Mono.MonoVarKernel _ "Eco" "Dynamic" name _) _ _ _ ->
            if isTyped name then
                ( calls + 1, refs )

            else
                ( calls, refs )

        Mono.MonoVarKernel _ "Eco" "Dynamic" name _ ->
            if isTyped name then
                ( calls, refs + 1 )

            else
                ( calls, refs )

        _ ->
            ( calls, refs )


isTyped : String -> Bool
isTyped name =
    name == "from" || name == "witnessFor"



-- CHECKING WITNESSES


{-| Adds to `acc` the reason a `witnessFor` call in `expr` is rejected, if it is.
-}
checkExpr : Mono.LayoutMap (List Mono.CtorShape) -> Mono.MonoExpr -> List String -> List String
checkExpr shapes expr acc =
    case expr of
        Mono.MonoCall _ (Mono.MonoVarKernel _ "Eco" "Dynamic" "witnessFor" _) _ _ callInfo ->
            case callInfo.printType of
                Just t ->
                    case rejection shapes t of
                        Just reason ->
                            ("at type " ++ typeName t ++ ": " ++ reason) :: acc

                        Nothing ->
                            acc

                Nothing ->
                    acc

        _ ->
            acc


{-| Why a witness of `t` is rejected, or `Nothing`.
-}
rejection : Mono.LayoutMap (List Mono.CtorShape) -> Mono.MonoType -> Maybe String
rejection shapes t =
    case findFunction shapes [ t ] Mono.layoutMapEmpty of
        Just reason ->
            Just reason

        Nothing ->
            if Mono.containsAnyMVar t then
                Just "the type has a type variable that nothing fixes; give it a concrete type with an annotation"

            else
                Nothing


{-| Looks through the types in `stack` (and the constructors of the custom types
among them, once each, as `shapes` gives them) for a function, or a type whose
values hold functions (`Visibility.functionBearingTypes`), and says which it
found. `seen` holds the custom types already entered; start it empty.
-}
findFunction : Mono.LayoutMap (List Mono.CtorShape) -> List Mono.MonoType -> Mono.LayoutMap () -> Maybe String
findFunction shapes stack seen =
    case stack of
        [] ->
            Nothing

        t :: rest ->
            case t of
                Mono.MFunction _ _ _ ->
                    Just ("it contains the function type " ++ typeName t)

                Mono.MList e ->
                    findFunction shapes (Hash.value e :: rest) seen

                Mono.MTuple shape ->
                    findFunction shapes (List.map Hash.value (Mono.tupleToList shape) ++ rest) seen

                Mono.MRecord fields ->
                    findFunction shapes (List.map Hash.value (Dict.values fields) ++ rest) seen

                Mono.MCustom home name args ->
                    if Set.member ( ModuleName.toComparableCanonical home, name ) Visibility.functionBearingTypes then
                        Just ("it contains " ++ typeName t ++ ", whose values hold functions")

                    else if Mono.layoutMapMember t seen then
                        findFunction shapes rest seen

                    else
                        let
                            fieldTypes =
                                Mono.layoutMapGet t shapes
                                    |> Maybe.withDefault []
                                    |> List.concatMap .fieldTypes
                        in
                        findFunction shapes (List.map Hash.value args ++ fieldTypes ++ rest) (Mono.layoutMapInsert t () seen)

                _ ->
                    findFunction shapes rest seen


{-| An Elm-like name of `t`, for messages.
-}
typeName : Mono.MonoType -> String
typeName t =
    typeNameHelp False t


typeNameHelp : Bool -> Mono.MonoType -> String
typeNameHelp nested t =
    let
        paren s =
            if nested then
                "(" ++ s ++ ")"

            else
                s
    in
    case t of
        Mono.MInt ->
            "Int"

        Mono.MFloat ->
            "Float"

        Mono.MBool ->
            "Bool"

        Mono.MChar ->
            "Char"

        Mono.MString ->
            "String"

        Mono.MUnit ->
            "()"

        Mono.MList e ->
            paren ("List " ++ typeNameHelp True (Hash.value e))

        Mono.MTuple shape ->
            "( " ++ String.join ", " (List.map (Hash.value >> typeNameHelp False) (Mono.tupleToList shape)) ++ " )"

        Mono.MRecord fields ->
            "{ "
                ++ String.join ", " (List.map (\( n, ft ) -> n ++ " : " ++ typeNameHelp False (Hash.value ft)) (Dict.toList fields))
                ++ " }"

        Mono.MCustom (ModuleName.Canonical _ home) name args ->
            if List.isEmpty args then
                home ++ "." ++ name

            else
                paren (String.join " " ((home ++ "." ++ name) :: List.map (Hash.value >> typeNameHelp True) args))

        Mono.MFunction _ args result ->
            paren (String.join " -> " (List.map (Hash.value >> typeNameHelp True) (args ++ [ result ])))

        Mono.MVar _ _ ->
            "a"



-- LOCATING THE USES


{-| One message per use outside eco/system of a specialization that leads to a
rejected witness, each naming the user's specialization and position; the
eco/system specializations themselves when no outside use is found.
-}
locate : Mono.SpecializationRegistry -> Array.Array (Maybe Mono.MonoNode) -> Dict Int (List String) -> List String
locate registry nodes reasonsBySpec =
    let
        refsOf : Int -> List ( Int, A.Region )
        refsOf specId =
            case Array.get specId nodes |> Maybe.andThen identity |> Maybe.andThen nodeExpr of
                Just e ->
                    Traverse.foldExpr
                        (\ex acc ->
                            case ex of
                                Mono.MonoVarGlobal region target _ ->
                                    ( target, region ) :: acc

                                _ ->
                                    acc
                        )
                        []
                        e

                Nothing ->
                    []

        allRefs : List ( Int, List ( Int, A.Region ) )
        allRefs =
            List.map (\i -> ( i, refsOf i )) (List.range 0 (Array.length nodes - 1))

        -- eco/system specializations that reach a rejected witness, with the reasons, to a fixed point.
        spread : Dict Int (List String) -> Dict Int (List String)
        spread reach =
            let
                next =
                    List.foldl
                        (\( caller, refs ) acc ->
                            if isEcoSystem registry caller && not (Dict.member caller acc) then
                                case List.filterMap (\( target, _ ) -> Dict.get target acc) refs |> List.concat of
                                    [] ->
                                        acc

                                    reasons ->
                                        Dict.insert caller reasons acc

                            else
                                acc
                        )
                        reach
                        allRefs
            in
            if Dict.size next == Dict.size reach then
                reach

            else
                spread next

        reach0 =
            spread reasonsBySpec

        outside =
            List.concatMap
                (\( caller, refs ) ->
                    if isEcoSystem registry caller then
                        []

                    else
                        List.concatMap
                            (\( target, region ) ->
                                case Dict.get target reach0 of
                                    Just reasons ->
                                        List.map (\reason -> message (specName registry caller) region reason) (unique reasons)

                                    Nothing ->
                                        []
                            )
                            refs
                )
                allRefs
    in
    if List.isEmpty outside then
        Dict.toList reasonsBySpec
            |> List.concatMap (\( specId, reasons ) -> List.map (message (specName registry specId) A.zero) reasons)

    else
        unique outside


unique : List String -> List String
unique xs =
    List.foldl
        (\x ( seen, acc ) ->
            if Set.member x seen then
                ( seen, acc )

            else
                ( Set.insert x seen, x :: acc )
        )
        ( Set.empty, [] )
        xs
        |> Tuple.second
        |> List.reverse


message : String -> A.Region -> String -> String
message where_ (A.Region (A.Position line col) _) reason =
    where_
        ++ ": line "
        ++ String.fromInt line
        ++ ", column "
        ++ String.fromInt col
        ++ ": Dynamic.witness (behind Dynamic.to, Dynamic.toAs and Json.Auto.decoder) "
        ++ reason
        ++ "."


isEcoSystem : Mono.SpecializationRegistry -> Int -> Bool
isEcoSystem registry specId =
    case Array.get specId registry.reverseMapping |> Maybe.andThen identity of
        Just ( Mono.Global (ModuleName.Canonical pkg _) _, _ ) ->
            pkg == ( "eco", "system" )

        _ ->
            False


{-| The name of the specialization `specId` as `Module.name`, as
`Compiler.Monomorphize.ValidateLimits` names it.
-}
specName : Mono.SpecializationRegistry -> Int -> String
specName registry specId =
    case Array.get specId registry.reverseMapping |> Maybe.andThen identity of
        Just ( Mono.Global (ModuleName.Canonical _ home) name, _ ) ->
            home ++ "." ++ name

        Just ( Mono.Accessor field, _ ) ->
            "." ++ field

        Nothing ->
            "<spec " ++ String.fromInt specId ++ ">"



-- NODES


nodeExpr : Mono.MonoNode -> Maybe Mono.MonoExpr
nodeExpr node =
    case node of
        Mono.MonoDefine e _ ->
            Just e

        Mono.MonoTailFunc _ e _ ->
            Just e

        Mono.MonoPortIncoming e _ ->
            Just e

        Mono.MonoPortOutgoing e _ ->
            Just e

        _ ->
            Nothing


withNodeExpr : Mono.MonoNode -> Mono.MonoExpr -> Mono.MonoNode
withNodeExpr node e =
    case node of
        Mono.MonoDefine _ t ->
            Mono.MonoDefine e t

        Mono.MonoTailFunc params _ t ->
            Mono.MonoTailFunc params e t

        Mono.MonoPortIncoming _ t ->
            Mono.MonoPortIncoming e t

        Mono.MonoPortOutgoing _ t ->
            Mono.MonoPortOutgoing e t

        _ ->
            node
