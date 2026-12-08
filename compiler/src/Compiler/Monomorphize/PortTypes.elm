module Compiler.Monomorphize.PortTypes exposing (check)

{-| Rejects the port and flags types a native program cannot carry.

On native code a port carries an Elm value, not JSON: the host reads an
outgoing value in place, and builds an incoming value, or the program's flags,
by the type's `eco.type_table` entry (PORT\_002, PORT\_007). Canonicalization
accepts any named type there whose arguments it accepts
(`Compiler.Canonicalize.Effects.checkPayload` with `NativePorts`), because it
cannot see what a named type holds. This check, run right after
monomorphization on the concrete types, sees all of it: every port's
`payloadType` and the host flags' `flagsType`, with the constructor fields of
every custom type inside them, as the graph's `ctorShapes` gives them.

A type is rejected when it holds, anywhere:

  - a function, or a type whose values hold functions (`Cmd`, `Task`, a
    `Decoder`, ...), by `DynamicTypes.findFunction`, the rule `Dynamic.witness`
    follows;
  - a type variable nothing fixed;
  - a type the runtime can neither read nor build (`Visibility.opaqueTypes`:
    `Regex`, a `SeqDict`, a `FileSystem.Handle`, eco/system's `JsArray`, which
    is inside every `Kv`, ...). elm/core's `Elm.JsArray` is accepted inside an
    `Array`, which the runtime builds as a whole: an `Array`'s element type is
    checked, and its constructors are not entered;
  - a custom type with no constructors in the table.

For the last two rules, a custom type is looked into through its constructors'
fields only, where its arguments are substituted, so an argument no field uses
(a phantom, as in `Id Regex` for `type Id a = Id Int`) is accepted: no value
of it is ever read or built. A function is still refused anywhere, phantom
arguments included, as for a Dynamic witness. eco/system's `Environment` flags
are not host flags (`flagsType` is `Nothing`), so they are not checked.

@docs check

-}

import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Kernel.Visibility as Visibility
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Compiler.Monomorphize.DynamicTypes as DynamicTypes
import Dict
import Hash
import Set


{-| Returns `graph` unchanged when every port payload type and the host flags'
type can cross, or `Err` with a message that starts `PORT TYPE` and has one
line per rejected port or flags, naming it (`Module.port`, or `the flags`), its
type and the offending part.
-}
check : Mono.MonoGraph -> Result String Mono.MonoGraph
check ((Mono.MonoGraph g) as graph) =
    let
        portProblems =
            List.filterMap
                (\port_ ->
                    rejection g.ctorShapes port_.payloadType
                        |> Maybe.map (message ("the port " ++ portName g.registry port_) port_.payloadType)
                )
                g.ports

        flagsProblems =
            case g.flagsType of
                Just flagsType ->
                    rejection g.ctorShapes flagsType
                        |> Maybe.map (message "the flags" flagsType)
                        |> Maybe.map List.singleton
                        |> Maybe.withDefault []

                Nothing ->
                    []
    in
    case List.sort portProblems ++ flagsProblems of
        [] ->
            Ok graph

        problems ->
            Err ("PORT TYPE\n" ++ String.join "\n" problems)


{-| The line for one rejected type: who carries it, the type and why.
-}
message : String -> Mono.MonoType -> String -> String
message carrier t reason =
    carrier ++ ", of type " ++ DynamicTypes.typeName t ++ ": " ++ reason


{-| The port's name qualified by its module, `Module.port`, found by its key in
the registry; the bare name when no live specialization has that key.
-}
portName : Mono.SpecializationRegistry -> Mono.PortRegistration -> String
portName registry port_ =
    Registry.foldlLive
        (\_ global _ found ->
            case ( found, global ) of
                ( Nothing, Mono.Global (ModuleName.Canonical _ moduleName) _ ) ->
                    if Mono.toComparableGlobal global == port_.key then
                        Just (moduleName ++ "." ++ port_.name)

                    else
                        Nothing

                _ ->
                    found
        )
        Nothing
        registry
        |> Maybe.withDefault port_.name


{-| Why a value of `t` cannot cross a port, or `Nothing` when it can.
-}
rejection : Mono.LayoutMap (List Mono.CtorShape) -> Mono.MonoType -> Maybe String
rejection shapes t =
    case DynamicTypes.findFunction shapes [ t ] Mono.layoutMapEmpty of
        Just reason ->
            Just reason

        Nothing ->
            if Mono.containsAnyMVar t then
                Just "it has a type variable that nothing fixes"

            else
                findUnbuildable shapes [ t ] Mono.layoutMapEmpty


{-| Looks through the types in `stack`, and the constructors' fields of the
custom types among them, once each, for a type the runtime cannot read or
build. An `Array` is looked into through its element type instead.
-}
findUnbuildable : Mono.LayoutMap (List Mono.CtorShape) -> List Mono.MonoType -> Mono.LayoutMap () -> Maybe String
findUnbuildable shapes stack seen =
    case stack of
        [] ->
            Nothing

        t :: rest ->
            case t of
                Mono.MList e ->
                    findUnbuildable shapes (Hash.value e :: rest) seen

                Mono.MTuple shape ->
                    findUnbuildable shapes (List.map Hash.value (Mono.tupleToList shape) ++ rest) seen

                Mono.MRecord fields ->
                    findUnbuildable shapes (List.map Hash.value (Dict.values fields) ++ rest) seen

                Mono.MCustom home name args ->
                    if home == ModuleName.array && name == "Array" then
                        -- The runtime builds an Array whole; only its elements are the program's.
                        findUnbuildable shapes (List.map Hash.value args ++ rest) seen

                    else if Set.member ( ModuleName.toComparableCanonical home, name ) Visibility.opaqueTypes then
                        Just ("it contains " ++ DynamicTypes.typeName t ++ ", a type whose values the runtime can neither read nor build")

                    else if Mono.layoutMapMember t seen then
                        findUnbuildable shapes rest seen

                    else
                        case Mono.layoutMapGet t shapes |> Maybe.withDefault [] of
                            [] ->
                                Just ("it contains " ++ DynamicTypes.typeName t ++ ", a type with no constructors")

                            ctors ->
                                -- The fields hold the arguments that values carry; a phantom one is never built.
                                findUnbuildable shapes
                                    (List.concatMap .fieldTypes ctors ++ rest)
                                    (Mono.layoutMapInsert t () seen)

                _ ->
                    findUnbuildable shapes rest seen
