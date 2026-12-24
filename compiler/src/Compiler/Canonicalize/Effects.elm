module Compiler.Canonicalize.Effects exposing
    ( canonicalize, canonicalizeWith
    , PortTarget(..), checkPayload
    )

{-| A module's `port` declarations and its `effect module` header follow rules
that ordinary values do not, and this module checks those rules while turning
a module's `Src.Effects` into `Can.Effects`.

A module has no effects, a list of ports, or an effect manager.

A _port_ is a value whose annotation, once every alias is expanded, has one of
two shapes. An outgoing port is `payload -> Cmd msg`, where `msg` is a type
variable. An incoming port is `(payload -> msg) -> Sub msg`, where the
callback's result and the `Sub`'s argument are the same type variable. The
_payload_ is the type of the value the port carries, and only some types may
be one; `checkPayload` decides which, for a `PortTarget`.

An _effect manager_ is a module with an `effect module` header. It must define
`init`, `onEffects` and `onSelfMsg`; `cmdMap` too if it manages commands, and
`subMap` if it manages subscriptions. The header names the type that represents
its commands, its subscriptions, or both, and each named type must be one of
the custom types passed in.

Problems are reported as `Compiler.Canonicalize.Error` errors, with
the error-collecting behaviour of the `Compiler.Reporting.Result` combinators.


# Canonicalization

@docs canonicalize, canonicalizeWith


# Payloads

@docs PortTarget, checkPayload

-}

import Compiler.Canonicalize.Environment as Env
import Compiler.Canonicalize.Error as Error
import Compiler.Canonicalize.Type as Type
import Compiler.Core.Annotation as A
import Compiler.Core.Name as Name exposing (Name)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Canonical.Alias as Type
import Compiler.IR.Source as Src
import Compiler.Reporting.Result as ReportingResult
import Dict exposing (Dict)



-- ====== RESULT ======


{-| A canonicalization computation that can fail with one or more
`Error.Error`s. It is a name for `ReportingResult.RResult` with the error type
fixed, not a new type.
-}
type alias EResult i w a =
    ReportingResult.RResult i w Error.Error a



-- ====== PORT TARGET ======


{-| The way a module's ports are compiled, which decides the payload types they
may carry (see `checkPayload`).

`JsPorts` is for JavaScript output, where a port's value is converted to or from
a JavaScript value by a codec made from its payload type.

`NativePorts` is for the typed path, whose ports carry Elm values without a
codec, and so may have more payload types.

-}
type PortTarget
    = JsPorts
    | NativePorts



-- ====== CANONICALIZE ======


{-| Returns the canonical form of `effects` for ports compiled to JavaScript, as
`canonicalizeWith JsPorts` does.
-}
canonicalize :
    Env.Env
    -> List (A.Located Src.Value)
    -> Dict Name.Name union
    -> Src.Effects
    -> EResult i w Can.Effects
canonicalize =
    canonicalizeWith JsPorts


{-| Returns the canonical form of `effects`, checking it against the module's
top-level `values` and the custom types in `unions`.

Each port's annotation is canonicalized in `env` and classified as `Incoming`
or `Outgoing`; the ports are returned keyed by name.

For an effect manager, the result carries the regions of the names of the
`init`, `onEffects` and `onSelfMsg` definitions, in that order, and the names
of the effect types, each of which must be a key of `unions`. A missing function
is reported at the region of the header's `effect module` keywords. `cmdMap`
and `subMap` are looked for only after every effect type has been found, so a
header naming an unknown type reports that and not a missing `cmdMap` or
`subMap`; for a manager of both, `subMap` is looked for only once `cmdMap` has
been found.

Each port's payload is checked by `checkPayload target`.

-}
canonicalizeWith :
    PortTarget
    -> Env.Env
    -> List (A.Located Src.Value)
    -> Dict Name.Name union
    -> Src.Effects
    -> EResult i w Can.Effects
canonicalizeWith target env values unions effects =
    case effects of
        Src.NoEffects ->
            ReportingResult.ok Can.NoEffects

        Src.Ports ports ->
            ReportingResult.traverse (canonicalizePort target env) ports
                |> ReportingResult.map (Can.Ports << Dict.fromList)

        Src.Manager region manager ->
            let
                dict : Dict Name.Name A.Region
                dict =
                    Dict.fromList (List.map toNameRegion values)
            in
            ReportingResult.map Can.Manager (verifyManager region dict "init")
                |> ReportingResult.apply (verifyManager region dict "onEffects")
                |> ReportingResult.apply (verifyManager region dict "onSelfMsg")
                |> ReportingResult.apply
                    (case manager of
                        Src.Cmd ( _, ( _, cmdType ) ) ->
                            ReportingResult.map Can.Cmd (verifyEffectType cmdType unions)
                                |> ReportingResult.andThen
                                    (\result ->
                                        verifyManager region dict "cmdMap"
                                            |> ReportingResult.map (\_ -> result)
                                    )

                        Src.Sub ( _, ( _, subType ) ) ->
                            ReportingResult.map Can.Sub (verifyEffectType subType unions)
                                |> ReportingResult.andThen
                                    (\result ->
                                        verifyManager region dict "subMap"
                                            |> ReportingResult.map (\_ -> result)
                                    )

                        Src.Fx ( _, ( _, cmdType ) ) ( _, ( _, subType ) ) ->
                            ReportingResult.map Can.Fx (verifyEffectType cmdType unions)
                                |> ReportingResult.apply (verifyEffectType subType unions)
                                |> ReportingResult.andThen
                                    (\result ->
                                        verifyManager region dict "cmdMap"
                                            |> ReportingResult.map (\_ -> result)
                                    )
                                |> ReportingResult.andThen
                                    (\result ->
                                        verifyManager region dict "subMap"
                                            |> ReportingResult.map (\_ -> result)
                                    )
                    )



-- ====== CANONICALIZE PORT ======


{-| Returns a port's name and its canonical `Can.Port`, or the error saying why
its annotation is not an allowed port type.

The shape is read from the annotation with every alias expanded, while the
stored `func` is the canonical annotation as written. An annotation whose result
is neither a `Cmd` nor a `Sub` is rejected. An outgoing port with no payload
argument, more than one argument, or a `Cmd` argument that is not a type
variable is rejected, as is an incoming port of any shape other than
`(payload -> msg) -> Sub msg` with the same variable `msg` in both places. The
payload is checked by `checkPayload target`.

-}
canonicalizePort : PortTarget -> Env.Env -> Src.Port -> EResult i w ( Name.Name, Can.Port )
canonicalizePort target env (Src.Port _ ( _, A.At region portName ) tipe) =
    Type.toAnnotation env tipe
        |> ReportingResult.andThen
            (\(Can.Forall freeVars ctipe) ->
                case List.reverse (Type.delambda (Type.deepDealias ctipe)) of
                    (Can.TType home name [ msg ]) :: revArgs ->
                        if home == ModuleName.cmd && name == Name.cmd then
                            case revArgs of
                                [] ->
                                    ReportingResult.throw (Error.PortTypeInvalid region portName Error.CmdNoArg)

                                [ outgoingType ] ->
                                    case msg of
                                        Can.TVar _ ->
                                            case checkPayload target outgoingType of
                                                Ok payload ->
                                                    ReportingResult.ok
                                                        ( portName
                                                        , Can.Outgoing
                                                            { freeVars = freeVars
                                                            , payload = payload
                                                            , func = ctipe
                                                            }
                                                        )

                                                Err ( badType, err ) ->
                                                    ReportingResult.throw (Error.PortPayloadInvalid region portName badType err)

                                        _ ->
                                            ReportingResult.throw (Error.PortTypeInvalid region portName Error.CmdBadMsg)

                                _ ->
                                    ReportingResult.throw (Error.PortTypeInvalid region portName (Error.CmdExtraArgs (List.length revArgs)))

                        else if home == ModuleName.sub && name == Name.sub then
                            case revArgs of
                                [ Can.TLambda _ incomingType (Can.TVar msg1) ] ->
                                    case msg of
                                        Can.TVar msg2 ->
                                            if msg1 == msg2 then
                                                case checkPayload target incomingType of
                                                    Ok payload ->
                                                        ReportingResult.ok
                                                            ( portName
                                                            , Can.Incoming
                                                                { freeVars = freeVars
                                                                , payload = payload
                                                                , func = ctipe
                                                                }
                                                            )

                                                    Err ( badType, err ) ->
                                                        ReportingResult.throw (Error.PortPayloadInvalid region portName badType err)

                                            else
                                                ReportingResult.throw (Error.PortTypeInvalid region portName Error.SubBad)

                                        _ ->
                                            ReportingResult.throw (Error.PortTypeInvalid region portName Error.SubBad)

                                _ ->
                                    ReportingResult.throw (Error.PortTypeInvalid region portName Error.SubBad)

                        else
                            ReportingResult.throw (Error.PortTypeInvalid region portName Error.NotCmdOrSub)

                    _ ->
                        ReportingResult.throw (Error.PortTypeInvalid region portName Error.NotCmdOrSub)
            )



-- ====== VERIFY MANAGER ======


{-| Returns `name` if it is a key of `unions`, and otherwise an
`EffectNotFound` error at `region`.
-}
verifyEffectType : A.Located Name.Name -> Dict Name.Name a -> EResult i w Name.Name
verifyEffectType (A.At region name) unions =
    if Dict.member name unions then
        ReportingResult.ok name

    else
        ReportingResult.throw (Error.EffectNotFound region name)


{-| Returns a value's name with the region of that name.
-}
toNameRegion : A.Located Src.Value -> ( Name.Name, A.Region )
toNameRegion (A.At _ (Src.Value v)) =
    let
        ( _, A.At region name ) =
            v.name
    in
    ( name, region )


{-| Returns the region of the name of the definition of `name` in `values`,
and otherwise an `EffectFunctionNotFound` error at `tagRegion`, the region of
the header's `effect module` keywords.
-}
verifyManager : A.Region -> Dict Name.Name A.Region -> Name.Name -> EResult i w A.Region
verifyManager tagRegion values name =
    case Dict.get name values of
        Just region ->
            ReportingResult.ok region

        Nothing ->
            ReportingResult.throw (Error.EffectFunctionNotFound tagRegion name)



-- ====== CHECK PAYLOAD TYPES ======


{-| Checks whether a type can be carried by a port, or be a program's flags,
compiled for `target`.

For `JsPorts` the allowed types are `Int`, `Float`, `Bool`, `String`,
`Json.Encode.Value`, `Bytes.Bytes`, the unit type, a `List`, `Maybe` or `Array`
of an allowed type, and tuples and closed records whose parts are all allowed.
Every other type is rejected, including `Char`, type variables, functions,
extensible records and any other named type.

`NativePorts` also allows `Char`, and any other named type whose arguments are
all allowed, as a `Can.PayloadNative` carrying the type: `Dict`, `Set`, custom
types and `Dynamic` among them. Type variables, functions and extensible
records are still rejected. What a named type holds is not looked at here, so
an accepted type can still be refused after monomorphization, by
`Compiler.Monomorphize.PortTypes`.

An alias is expanded before it is checked. An `Ok` carries the type as a
`Can.Payload`. An `Err` carries the first offending part, which may be the whole
type, and why it is rejected. Tuple parts and a named type's arguments are
checked left to right, and record fields in the order of their names.

-}
checkPayload : PortTarget -> Can.Type Name -> Result ( Can.Type Name, Error.InvalidPayload ) Can.Payload
checkPayload target tipe =
    case tipe of
        Can.TAlias _ _ args aliasedType ->
            checkPayload target (Type.dealias args aliasedType)

        Can.TType home name args ->
            case args of
                [] ->
                    if isJson home name then
                        Ok Can.PayloadValue

                    else if isString home name then
                        Ok Can.PayloadString

                    else if isBasics home Name.int name then
                        Ok Can.PayloadInt

                    else if isBasics home Name.float name then
                        Ok Can.PayloadFloat

                    else if isBasics home Name.bool name then
                        Ok Can.PayloadBool

                    else if isBytes home name then
                        Ok Can.PayloadBytes

                    else
                        checkNative target tipe name args

                [ arg ] ->
                    if isList home name then
                        Result.map Can.PayloadList (checkPayload target arg)

                    else if isMaybe home name then
                        Result.map Can.PayloadMaybe (checkPayload target arg)

                    else if isArray home name then
                        Result.map Can.PayloadArray (checkPayload target arg)

                    else
                        checkNative target tipe name args

                _ ->
                    checkNative target tipe name args

        Can.TUnit ->
            Ok Can.PayloadUnit

        Can.TTuple a b cs ->
            Result.map3 Can.PayloadTuple
                (checkPayload target a)
                (checkPayload target b)
                (case cs of
                    Just c ->
                        Result.map Just (checkPayload target c)

                    Nothing ->
                        Ok Nothing
                )

        Can.TVar name ->
            Err ( tipe, Error.TypeVariable name )

        Can.TLambda _ _ _ ->
            Err ( tipe, Error.Function )

        Can.TRecord _ (Just _) ->
            Err ( tipe, Error.ExtendedRecord )

        Can.TRecord fields Nothing ->
            Dict.foldl
                (\fieldName field acc -> Result.andThen (\payloads -> Result.map (\payload -> Dict.insert fieldName payload payloads) (checkFieldPayload target field)) acc)
                (Ok Dict.empty)
                fields
                |> Result.map Can.PayloadRecord


{-| Checks a named type `tipe`, called `name`, with arguments `args`, that is
none of the types both targets allow. `JsPorts` rejects it as an unsupported
type. `NativePorts` accepts it as a `Can.PayloadNative` when every argument is
allowed, checking them left to right.
-}
checkNative : PortTarget -> Can.Type Name -> Name.Name -> List (Can.Type Name) -> Result ( Can.Type Name, Error.InvalidPayload ) Can.Payload
checkNative target tipe name args =
    case target of
        JsPorts ->
            Err ( tipe, Error.UnsupportedType name )

        NativePorts ->
            List.foldl
                (\arg acc -> Result.andThen (\() -> Result.map (\_ -> ()) (checkPayload target arg)) acc)
                (Ok ())
                args
                |> Result.map (\() -> Can.PayloadNative tipe)


{-| Checks the type of a record field as `checkPayload` does, keeping the
field's index.
-}
checkFieldPayload : PortTarget -> Can.FieldType Name -> Result ( Can.Type Name, Error.InvalidPayload ) ( Int, Can.Payload )
checkFieldPayload target (Can.FieldType index tipe) =
    Result.map (Tuple.pair index) (checkPayload target tipe)


{-| Tells whether the type named `name` in module `home` is the `Basics` type
named `basicsName`.
-}
isBasics : ModuleName.Canonical -> Name.Name -> Name.Name -> Bool
isBasics home basicsName name =
    home
        == ModuleName.basics
        && name
        == basicsName


{-| Tells whether the type named `name` in module `home` is `String.String`.
-}
isString : ModuleName.Canonical -> Name.Name -> Bool
isString home name =
    home
        == ModuleName.string
        && name
        == Name.string


{-| Tells whether the type named `name` in module `home` is `Json.Encode.Value`.
-}
isJson : ModuleName.Canonical -> Name.Name -> Bool
isJson home name =
    (home == ModuleName.jsonEncode)
        && (name == Name.value)


{-| Tells whether the type named `name` in module `home` is `List.List`.
-}
isList : ModuleName.Canonical -> Name.Name -> Bool
isList home name =
    home
        == ModuleName.list
        && name
        == Name.list


{-| Tells whether the type named `name` in module `home` is `Maybe.Maybe`.
-}
isMaybe : ModuleName.Canonical -> Name.Name -> Bool
isMaybe home name =
    home
        == ModuleName.maybe
        && name
        == Name.maybe


{-| Tells whether the type named `name` in module `home` is `Array.Array`.
-}
isArray : ModuleName.Canonical -> Name.Name -> Bool
isArray home name =
    home
        == ModuleName.array
        && name
        == Name.array


{-| Tells whether the type named `name` in module `home` is `Bytes.Bytes`.
-}
isBytes : ModuleName.Canonical -> Name.Name -> Bool
isBytes home name =
    home
        == ModuleName.bytes
        && name
        == Name.bytes
