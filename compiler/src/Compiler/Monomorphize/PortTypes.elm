module Compiler.Monomorphize.PortTypes exposing (check)

{-| On the typed path a port, or a program's flags, carries an Elm value and not
JSON, so its type must be one whose values can be read and built outside Elm
code, going by the type alone. This module rejects the types that are not.

Each module's compilation has already checked these types
(`Compiler.Canonicalize.Effects.checkPayload` with `NativePorts`), but that check
does not look at what most named types hold. The check here runs on the
monomorphized graph, where the types are concrete. It looks at the `payloadType`
of each registered port and at the graph's `flagsType`, the type of the flags a
host gives, and follows a custom type into its constructors' fields, which the
graph's `ctorShapes` has. A program that takes eco/system's `Environment` as its
flags has no `flagsType`, so its flags are not checked.

A type is rejected when it holds:

  - a function, or a type whose values hold functions, such as `Cmd`, `Task` or
    a `Decoder` (`DynamicTypes.findFunction`);
  - a type variable that nothing fixed;
  - a type of `Visibility.opaqueTypes`, whose values must not be taken apart by
    following the type's declaration, such as `Regex` or a `SeqDict`.
    eco/system's `JsArray` is one, and the nodes of a `Kv` hold it. elm/core's
    `Elm.JsArray` is one too, but this rule does not look into the constructors
    of an `Array`, only at its element type;
  - a custom type with no constructors in `ctorShapes`;
  - a custom type that is not in `ctorShapes`, since it is an instantiation of a nested
    type (`Compiler.Monomorphize.NestedTypes`) that the program does not name. A value
    that comes in could go on to any depth.

A type argument that no field uses is a _phantom_, such as the `Regex` of
`Id Regex` for `type Id a = Id Int`. The last two rules look into a custom type
other than `Array` through its fields alone, so they accept any phantom. The
first two do look at the arguments, so a function or a type variable is refused
even there.

@docs check

-}

import Array
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Kernel.Visibility as Visibility
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Compiler.Monomorphize.DynamicTypes as DynamicTypes
import Dict
import Hash
import Set


{-| Returns `graph` unchanged when no port payload type and no host flags type is
rejected, or `Err` with a message whose first line is `PORT TYPE`. A line follows
for each rejected port, in sorted order, and then one for the flags if they are
rejected. It names the port or `the flags`, the type, and the first problem found
in it.
-}
check : Mono.MonoGraph -> Result String Mono.MonoGraph
check ((Mono.MonoGraph g) as graph) =
    let
        portProblems =
            List.filterMap
                (\port_ ->
                    rejection g.ctorShapes port_.payloadType
                        |> Maybe.map (\reason -> message ("the port " ++ portName g.registry port_) port_.payloadType reason)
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


{-| Returns the line for one rejected type: what carries it, the type and why.
-}
message : String -> Mono.MonoType -> String -> String
message carrier t reason =
    carrier ++ ", of type " ++ DynamicTypes.typeName t ++ ": " ++ reason


{-| Returns the port's name qualified by its module, as `Module.port`. The
module is found by looking up the port's key in the registry; when no live
specialization has that key, the result is the bare name.
-}
portName : Mono.SpecializationRegistry -> Mono.PortRegistration -> String
portName registry port_ =
    Array.foldl
        (\entry found ->
            case ( found, entry ) of
                ( Nothing, Just ((Mono.Global (ModuleName.Canonical _ moduleName) _) as global) ) ->
                    if Mono.toComparableGlobal global == port_.key then
                        Just (moduleName ++ "." ++ port_.name)

                    else
                        Nothing

                _ ->
                    found
        )
        Nothing
        (Registry.globals registry)
        |> Maybe.withDefault port_.name


{-| Returns why `t` is rejected, or `Nothing` when it is accepted.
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


{-| Looks through the types in `stack` for an opaque type or a custom type with no
constructors in `shapes` or no entry there. Returns text that names the first one found, or
`Nothing`.

A custom type is searched through its constructors' fields and not its
arguments, except that an `Array` is searched through its element type. `seen`
holds the custom types already entered, and should be empty at first.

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
                        -- An Array's fields hold elm/core's JsArray, which is opaque.
                        findUnbuildable shapes (List.map Hash.value args ++ rest) seen

                    else if Set.member ( ModuleName.toComparableCanonical home, name ) Visibility.opaqueTypes then
                        Just ("it contains " ++ DynamicTypes.typeName t ++ ", a type whose values the runtime can neither read nor build")

                    else if Mono.layoutMapMember t seen then
                        findUnbuildable shapes rest seen

                    else
                        case Mono.layoutMapGet t shapes of
                            Nothing ->
                                Just ("it contains " ++ DynamicTypes.typeName t ++ ", and so on: a type that holds itself at larger and larger types, which I cannot describe to the runtime")

                            Just [] ->
                                Just ("it contains " ++ DynamicTypes.typeName t ++ ", a type with no constructors")

                            Just ctors ->
                                -- Not the arguments: a phantom one is in no value.
                                findUnbuildable shapes
                                    (List.concatMap .fieldTypes ctors ++ rest)
                                    (Mono.layoutMapInsert t () seen)

                _ ->
                    findUnbuildable shapes rest seen
