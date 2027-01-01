module Compiler.Monomorphize.DynamicTypes exposing (run, findFunction, typeName, namesTyped)

{-| A `Dynamic` value carries the run-time id of its type, and the kernel that
makes one of an Elm value must be told that id. This module finds the type at
each call that needs an id, and rejects the uses that cannot be supported.

It handles two kernels: `Eco.Kernel.Dynamic.from`, which makes a `Dynamic`
of a value, and `Eco.Kernel.Dynamic.witnessFor`, which makes a `Witness a`, a
value that stands for the type `a`. Each is called in a polymorphic Elm wrapper,
in the module `Dynamic.Internal`. Monomorphization makes a copy of the wrapper
for each type it is used at, so the kernel call in a copy shows that type: in
its argument for `from`, and in its result for `witnessFor`.
`run` records it in the call's `CallInfo.printType`. Code generation passes the
kernel the id of that type.

The types must be closed before `run` sees them. Pruning, which turns open
`number` variables into `Int`, leaves the types in `printType` as they are.

A witness allows a value to be taken out of a `Dynamic` at the witnessed type.
For two kinds of type that can be unsound, and `run` rejects the witness:

  - A type with a function in it, or with a type whose values hold functions,
    such as `Cmd`, `Task` or a `Decoder`
    (`Compiler.IR.Kernel.Visibility.functionBearingTypes`). Type ids ignore
    lambda sets, so a function could reach a call that was compiled for a known
    set of functions that leaves it out.
  - A type with a type variable that nothing fixed. Different unfixed variables
    have one type id, so the id does not tell what the value is.

`from` accepts any type, since it only puts a value in.

`findFunction` and `typeName` also serve `Compiler.Monomorphize.PortTypes`.

@docs run, findFunction, typeName, namesTyped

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


{-| Returns `graph` with `printType` set on the calls of the Dynamic kernels
`from` and `witnessFor`, or `Err` when a witness is rejected.

The error starts with the line `DYNAMIC TYPE`. Each line after it names a
specialization, a position, the type and the reason. The specialization
named is one outside the package eco/system that refers to a rejected witness,
directly or through specializations of eco/system, if there is one. It can be
from eco/experimental, the package of `Dynamic`. If there is none, the line names
the specialization that holds the witness, and the position is not a real one.

It crashes when either kernel is used other than as a call's callee, or when the
result of `witnessFor` is not a `Witness`.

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
when `from` or `witnessFor` is referred to other than as a call's callee.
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


{-| Returns the call `expr` with `printType` set when it calls the Dynamic kernel
`from` with one argument, or `witnessFor`, and `Nothing` for any other
expression. Crashes when the result of `witnessFor` is not a `Witness`.
-}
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


{-| Counts `expr` in a pair: the calls of `from` and `witnessFor`, then the
references to them. A fold over an expression visits the callee of a call too,
so the two numbers are equal when each reference is a callee.
-}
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


{-| Tells whether `expr` is a reference to the Dynamic kernel `from` or `witnessFor`, as a callee or
otherwise. `run` changes or rejects only a node that has such an expression in it. The expressions inside
`expr` are not looked at.
-}
namesTyped : Mono.MonoExpr -> Bool
namesTyped expr =
    case expr of
        Mono.MonoVarKernel _ "Eco" "Dynamic" name _ ->
            isTyped name

        _ ->
            False


{-| Tells whether the Dynamic kernel `name` is `from` or `witnessFor`.
-}
isTyped : String -> Bool
isTyped name =
    name == "from" || name == "witnessFor"



-- CHECKING WITNESSES


{-| Adds to `acc` why `expr` is rejected, if it is a `witnessFor` call at a type
that cannot have a witness. The expressions inside `expr` are not looked at.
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


{-| Returns why a witness of `t` is rejected, or `Nothing` when it is not.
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


{-| Looks through the types in `stack` for a function type, or a type whose values
hold functions (`Compiler.IR.Kernel.Visibility.functionBearingTypes`). Returns
text that names the first one found, or `Nothing`.

A custom type is searched through its type arguments, used in a field or not,
and through the constructor fields that `shapes` gives for it; one missing from
`shapes` is searched through its arguments alone. `seen` holds the custom types
already entered, and should be empty at first.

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


{-| Returns `t` written much as in Elm source, for messages. A custom type has its
module's name in front, and every type variable is written `a`.
-}
typeName : Mono.MonoType -> String
typeName t =
    typeNameHelp False t


{-| Does what `typeName` does, in parentheses when `nested` is `True` and the text
is a function type or a type applied to arguments.
-}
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


{-| Returns the lines of the error message for the rejected witnesses in
`reasonsBySpec`, which maps a SpecId to the reasons found in it.

A specialization _leads to_ a rejected witness when it is in `reasonsBySpec`, or
when it is from eco/system and refers to one that leads to a rejected witness.
There is a line for each reference to such a specialization, and each of its
reasons, from a specialization of any other package, with equal lines given
once. When there is no such reference, the lines name the specializations in
`reasonsBySpec` themselves, with no real position.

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

        -- Adds the eco/system specializations that refer to one in `reach`, until none is new.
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


{-| Returns `xs` without repeats, each string at the place where it first occurs.
-}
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


{-| Returns one line of the error message: the specialization `where_`, the start
of the region, and the reason.
-}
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


{-| Tells whether the specialization `specId` is of a global defined in the package
eco/system.
-}
isEcoSystem : Mono.SpecializationRegistry -> Int -> Bool
isEcoSystem registry specId =
    case Array.get specId registry.reverseMapping |> Maybe.andThen identity of
        Just ( Mono.Global (ModuleName.Canonical pkg _) _, _ ) ->
            pkg == ( "eco", "system" )

        _ ->
            False


{-| Returns the name of the specialization `specId` as `Module.name`, an accessor
as `.field`, or `<spec N>` when the registry has no entry for it.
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


{-| Returns the expression a node holds: the body of a definition, of a
tail-recursive function or of a port. Other nodes have none.
-}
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


{-| Returns `node` with the expression that `nodeExpr` gives replaced by `e`, or
`node` unchanged when it has none.
-}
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
