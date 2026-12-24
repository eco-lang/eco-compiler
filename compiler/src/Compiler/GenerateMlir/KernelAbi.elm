module Compiler.GenerateMlir.KernelAbi exposing
    ( KernelBackendAbiPolicy(..), kernelBackendAbiPolicy
    , KernelInstanceKey, KernelInstanceAbi
    , deriveKernelInstanceAbi, callInstanceResultType, callInstanceArgTypes, selectsByResult
    )

{-| A kernel function is implemented outside Elm, under a fixed symbol and with
fixed argument and result types, and generated code has to call it by exactly
those. This module decides both for one use of a kernel at one set of types, except
where the code that generates a call writes the symbol out itself, as for a call of
`Debug.toString`.

A _kernel instance_ is one kernel, named by `(prefix, home, name)`, used at one
list of monomorphized argument types and one result type. The same kernel used
at different types is a different instance, and may need a different symbol or
different ABI types. `KernelInstanceKey` names an instance, and
`deriveKernelInstanceAbi` turns it into a `KernelInstanceAbi`.

The symbol and the ABI types are two independent decisions.

The symbol is `<prefix>_Kernel_<home>_<name>`, the _root symbol_. Some kernels
also have _variants_, made for an Int, a Float or a Char, whose symbols add the
suffix `_Int`, `_Float` or `_Char` to it. What selects a variant depends on the
kernel:

  - The type of an argument, as for `List.cons` by the head, or the type two
    arguments share, as for `Utils.compare`.
  - The element type of the list or array the kernel returns, as for `List.map2`
    and `JsArray.map`.
  - The type of the result itself, as for `Crash.crash`.

`JsArray.initialize`, `indexedMap` and `initializeFromList` can have two suffixes:
`_Int` for their Int parameters, and then one for the element type, as in
`Elm_Kernel_JsArray_initialize_Int_Float`. The `case` in the code of
`kernelInstanceSymbol` lists the kernels for which this module selects a variant.
It looks at `home` and `name` and not at `prefix`, and it gives an instance it does
not list the root symbol.

The ABI types are `Types.monoTypeToAbi` of each argument type and of the
result type, whatever the symbol. An unsuffixed symbol therefore does not mean
boxed arguments: an Int argument of an unsuffixed kernel is still an `i64`.

A kernel's type can have a boxed type variable where a call has an Int, a Float
or a Char. `callInstanceResultType` and `callInstanceArgTypes` put the call's own
type into the instance in some of those places, so that the variant made for that
type is selected. A value that the variant takes or returns raw is then not boxed
for the call.

This module is distinct from `Compiler.Monomorphize.KernelAbi`, which helps to
decide, before code generation, which type variables of a kernel's type are
boxed.


# Backend ABI Policy

@docs KernelBackendAbiPolicy, kernelBackendAbiPolicy


# Per-Instance ABI

@docs KernelInstanceKey, KernelInstanceAbi
@docs deriveKernelInstanceAbi, callInstanceResultType, callInstanceArgTypes, selectsByResult

-}

import Compiler.GenerateMlir.Types as Types
import Compiler.IR.Kernel.Abi as Abi
import Compiler.IR.Mono as Mono
import Data.Set as EverySet
import Hash
import Mlir.Mlir exposing (MlirType)



-- KERNEL BACKEND ABI POLICY


{-| The rule by which a kernel instance's ABI types are chosen.

There is one rule, `ElmDerived`: each argument and the result take the ABI type
`Types.monoTypeToAbi` gives for its monomorphized type, so Int is `i64`, Float
`f64`, Char `i32`, a `number` type variable `i64`, and every other type
`!eco.value`.

-}
type KernelBackendAbiPolicy
    = ElmDerived


{-| The ABI policy applied to every kernel instance, which is `ElmDerived`.
-}
kernelBackendAbiPolicy : KernelBackendAbiPolicy
kernelBackendAbiPolicy =
    ElmDerived



-- PER-INSTANCE KERNEL ABI


{-| One kernel at one set of monomorphized types: a kernel instance.

`prefix`, `home` and `name` are the three parts of the root symbol,
`<prefix>_Kernel_<home>_<name>`, as in `Elm_Kernel_List_cons`.

-}
type alias KernelInstanceKey =
    { prefix : String
    , home : String
    , name : String
    , argTypes : List Mono.MonoType
    , resultType : Mono.MonoType
    }


{-| The symbol and the MLIR ABI types with which one kernel instance is
declared and called.
-}
type alias KernelInstanceAbi =
    { symbolName : String
    , abiArgTypes : List MlirType
    , abiResultType : MlirType
    }


{-| Returns the symbol and MLIR ABI types for a kernel instance.

The symbol is `<prefix>_Kernel_<home>_<name>`, with a `_Int`, `_Float` or
`_Char` suffix, or two, where the kernel has a variant for the instance's types,
as this module's docstring describes. The ABI types are `Types.monoTypeToAbi` of each argument
type and of the result type (the `ElmDerived` policy), chosen independently of
the symbol, so an Int, Float or Char argument or result always has its own
primitive MLIR type.

-}
deriveKernelInstanceAbi : KernelInstanceKey -> KernelInstanceAbi
deriveKernelInstanceAbi key =
    { symbolName = kernelInstanceSymbol key
    , abiArgTypes = List.map Types.monoTypeToAbi key.argTypes
    , abiResultType = Types.monoTypeToAbi key.resultType
    }


{-| Returns the symbol for a kernel instance: the root symbol, followed by the
suffix or suffixes of the variant where `home`, `name` and the argument types
match one of the cases below. An instance that matches none, such as
`Utils.compare` on two Strings, gets the root symbol, and so does one whose
suffix comes out empty, such as `Crash.crash` with a String result.
-}
kernelInstanceSymbol : KernelInstanceKey -> String
kernelInstanceSymbol key =
    let
        rootSymbol : String
        rootSymbol =
            key.prefix ++ "_Kernel_" ++ key.home ++ "_" ++ key.name

        suffixed : String -> String
        suffixed s =
            rootSymbol ++ s
    in
    case ( key.home, key.name, key.argTypes ) of
        ( "Utils", "compare", [ Mono.MInt, Mono.MInt ] ) ->
            suffixed "_Int"

        ( "Utils", "compare", [ Mono.MFloat, Mono.MFloat ] ) ->
            suffixed "_Float"

        ( "Utils", "compare", [ Mono.MChar, Mono.MChar ] ) ->
            suffixed "_Char"

        ( "Utils", "equal", [ Mono.MInt, Mono.MInt ] ) ->
            suffixed "_Int"

        ( "Utils", "equal", [ Mono.MFloat, Mono.MFloat ] ) ->
            suffixed "_Float"

        ( "Utils", "equal", [ Mono.MChar, Mono.MChar ] ) ->
            suffixed "_Char"

        ( "Utils", "notEqual", [ Mono.MInt, Mono.MInt ] ) ->
            suffixed "_Int"

        ( "Utils", "notEqual", [ Mono.MFloat, Mono.MFloat ] ) ->
            suffixed "_Float"

        ( "Utils", "notEqual", [ Mono.MChar, Mono.MChar ] ) ->
            suffixed "_Char"

        ( "Utils", "lt", [ Mono.MInt, Mono.MInt ] ) ->
            suffixed "_Int"

        ( "Utils", "lt", [ Mono.MFloat, Mono.MFloat ] ) ->
            suffixed "_Float"

        ( "Utils", "lt", [ Mono.MChar, Mono.MChar ] ) ->
            suffixed "_Char"

        ( "Utils", "le", [ Mono.MInt, Mono.MInt ] ) ->
            suffixed "_Int"

        ( "Utils", "le", [ Mono.MFloat, Mono.MFloat ] ) ->
            suffixed "_Float"

        ( "Utils", "le", [ Mono.MChar, Mono.MChar ] ) ->
            suffixed "_Char"

        ( "Utils", "gt", [ Mono.MInt, Mono.MInt ] ) ->
            suffixed "_Int"

        ( "Utils", "gt", [ Mono.MFloat, Mono.MFloat ] ) ->
            suffixed "_Float"

        ( "Utils", "gt", [ Mono.MChar, Mono.MChar ] ) ->
            suffixed "_Char"

        ( "Utils", "ge", [ Mono.MInt, Mono.MInt ] ) ->
            suffixed "_Int"

        ( "Utils", "ge", [ Mono.MFloat, Mono.MFloat ] ) ->
            suffixed "_Float"

        ( "Utils", "ge", [ Mono.MChar, Mono.MChar ] ) ->
            suffixed "_Char"

        ( "String", "fromNumber", [ Mono.MInt ] ) ->
            suffixed "_Int"

        ( "String", "fromNumber", [ Mono.MFloat ] ) ->
            suffixed "_Float"

        ( "Basics", "add", [ Mono.MInt, Mono.MInt ] ) ->
            suffixed "_Int"

        ( "Basics", "add", [ Mono.MFloat, Mono.MFloat ] ) ->
            suffixed "_Float"

        ( "Basics", "sub", [ Mono.MInt, Mono.MInt ] ) ->
            suffixed "_Int"

        ( "Basics", "sub", [ Mono.MFloat, Mono.MFloat ] ) ->
            suffixed "_Float"

        ( "Basics", "mul", [ Mono.MInt, Mono.MInt ] ) ->
            suffixed "_Int"

        ( "Basics", "mul", [ Mono.MFloat, Mono.MFloat ] ) ->
            suffixed "_Float"

        ( "Basics", "pow", [ Mono.MInt, Mono.MInt ] ) ->
            suffixed "_Int"

        ( "Basics", "pow", [ Mono.MFloat, Mono.MFloat ] ) ->
            suffixed "_Float"

        ( "List", "cons", [ Mono.MInt, _ ] ) ->
            suffixed "_Int"

        ( "List", "cons", [ Mono.MFloat, _ ] ) ->
            suffixed "_Float"

        ( "List", "cons", [ Mono.MChar, _ ] ) ->
            suffixed "_Char"

        ( "Json", "wrap", [ Mono.MInt ] ) ->
            suffixed "_Int"

        ( "Json", "wrap", [ Mono.MFloat ] ) ->
            suffixed "_Float"

        ( "Json", "wrap", [ Mono.MChar ] ) ->
            suffixed "_Char"

        -- The suffix names the value the decoder succeeds with.
        ( "Json", "succeed", [ Mono.MInt ] ) ->
            suffixed "_Int"

        ( "Json", "succeed", [ Mono.MFloat ] ) ->
            suffixed "_Float"

        ( "Json", "succeed", [ Mono.MChar ] ) ->
            suffixed "_Char"

        ( "Json", "decodeNull", [ Mono.MInt ] ) ->
            suffixed "_Int"

        ( "Json", "decodeNull", [ Mono.MFloat ] ) ->
            suffixed "_Float"

        ( "Json", "decodeNull", [ Mono.MChar ] ) ->
            suffixed "_Char"

        -- The suffix names the payload.
        ( "Scheduler", "succeed", [ Mono.MInt ] ) ->
            suffixed "_Int"

        ( "Scheduler", "succeed", [ Mono.MFloat ] ) ->
            suffixed "_Float"

        ( "Scheduler", "succeed", [ Mono.MChar ] ) ->
            suffixed "_Char"

        ( "Scheduler", "fail", [ Mono.MInt ] ) ->
            suffixed "_Int"

        ( "Scheduler", "fail", [ Mono.MFloat ] ) ->
            suffixed "_Float"

        ( "Scheduler", "fail", [ Mono.MChar ] ) ->
            suffixed "_Char"

        ( "JsArray", "singleton", [ Mono.MInt ] ) ->
            suffixed "_Int"

        ( "JsArray", "singleton", [ Mono.MFloat ] ) ->
            suffixed "_Float"

        ( "JsArray", "singleton", [ Mono.MChar ] ) ->
            suffixed "_Char"

        ( "JsArray", "push", [ Mono.MInt, _ ] ) ->
            suffixed "_Int"

        ( "JsArray", "push", [ Mono.MFloat, _ ] ) ->
            suffixed "_Float"

        ( "JsArray", "push", [ Mono.MChar, _ ] ) ->
            suffixed "_Char"

        -- The first argument is the Int index; the suffix names the element.
        ( "JsArray", "unsafeSet", [ Mono.MInt, Mono.MInt, _ ] ) ->
            suffixed "_Int"

        ( "JsArray", "unsafeSet", [ Mono.MInt, Mono.MFloat, _ ] ) ->
            suffixed "_Float"

        ( "JsArray", "unsafeSet", [ Mono.MInt, Mono.MChar, _ ] ) ->
            suffixed "_Char"

        -- These take `_Int` for an Int parameter, whatever the element type.
        ( "JsArray", "unsafeGet", [ Mono.MInt, _ ] ) ->
            suffixed "_Int"

        ( "JsArray", "slice", [ Mono.MInt, Mono.MInt, _ ] ) ->
            suffixed "_Int"

        ( "JsArray", "appendN", [ Mono.MInt, _, _ ] ) ->
            suffixed "_Int"

        -- These take the element suffix of the array they build, after any `_Int`.
        ( "JsArray", "initialize", [ Mono.MInt, Mono.MInt, _ ] ) ->
            suffixed ("_Int" ++ resultElementSuffix key.resultType)

        ( "JsArray", "initializeFromList", [ Mono.MInt, _ ] ) ->
            suffixed ("_Int" ++ resultElementSuffix key.resultType)

        ( "JsArray", "indexedMap", [ _, Mono.MInt, _ ] ) ->
            suffixed ("_Int" ++ resultElementSuffix key.resultType)

        ( "JsArray", "map", [ _, _ ] ) ->
            suffixed (resultElementSuffix key.resultType)

        -- These take the element suffix of the list they build.
        ( "List", "map2", _ ) ->
            suffixed (listElementSuffix key.resultType)

        ( "List", "map3", _ ) ->
            suffixed (listElementSuffix key.resultType)

        ( "List", "map4", _ ) ->
            suffixed (listElementSuffix key.resultType)

        ( "List", "map5", _ ) ->
            suffixed (listElementSuffix key.resultType)

        -- The first argument is the Int id; the suffix names the value.
        ( "MVar", "put", [ Mono.MInt, Mono.MInt ] ) ->
            suffixed "_Int"

        ( "MVar", "put", [ Mono.MInt, Mono.MFloat ] ) ->
            suffixed "_Float"

        ( "MVar", "put", [ Mono.MInt, Mono.MChar ] ) ->
            suffixed "_Char"

        -- The type variable is the result only: the suffix names the result type.
        ( "Crash", "crash", [ Mono.MString ] ) ->
            suffixed (primitiveSuffix key.resultType)

        ( "Debug", "todo", [ Mono.MString ] ) ->
            suffixed (primitiveSuffix key.resultType)

        ( "Dynamic", "unsafeValue", [ _ ] ) ->
            suffixed (primitiveSuffix key.resultType)

        -- The suffix names the payload.
        ( "Platform", "leaf", [ Mono.MString, v ] ) ->
            suffixed (primitiveSuffix v)

        -- The suffix names the value to be hashed.
        ( "FNV", "hashed", [ v ] ) ->
            suffixed (primitiveSuffix v)

        -- The suffix names the entry the encoder function is applied to.
        ( "Json", "addEntry", [ _, v, _ ] ) ->
            suffixed (primitiveSuffix v)

        -- The suffix names the value written or queued; the second argument is the stream's Int id.
        ( "Stream", "write", [ v, Mono.MInt ] ) ->
            suffixed (primitiveSuffix v)

        ( "Stream", "enqueue", [ v, Mono.MInt ] ) ->
            suffixed (primitiveSuffix v)

        -- The suffix names the custom stream's initial state.
        ( "Stream", "custom", [ _, v, Mono.MInt, Mono.MInt ] ) ->
            suffixed (primitiveSuffix v)

        _ ->
            rootSymbol


{-| Returns the suffix that names the element type of the array a `JsArray`
kernel builds: `"_Int"`, `"_Float"` or `"_Char"` when `resultType` is a
`JsArray` of Int, Float or Char, or a pair whose first component is one (the
result of `initializeFromList`), and `""` for any other element type, a type
variable included.
-}
resultElementSuffix : Mono.MonoType -> String
resultElementSuffix resultType =
    let
        elementSuffix : Mono.MonoType -> String
        elementSuffix arrayType =
            case arrayType of
                Mono.MCustom _ "JsArray" [ elementType ] ->
                    case Hash.value elementType of
                        Mono.MInt ->
                            "_Int"

                        Mono.MFloat ->
                            "_Float"

                        Mono.MChar ->
                            "_Char"

                        _ ->
                            ""

                _ ->
                    ""
    in
    case resultType of
        Mono.MTuple (Mono.T2 arrayType _) ->
            elementSuffix (Hash.value arrayType)

        _ ->
            elementSuffix resultType


{-| Returns the suffix that names the element type of the list a `List.mapN`
kernel builds: `"_Int"`, `"_Float"` or `"_Char"` when `resultType` is a list
of Int, Float or Char, and `""` for any other element type, a type variable
included.
-}
listElementSuffix : Mono.MonoType -> String
listElementSuffix resultType =
    case resultType of
        Mono.MList elementType ->
            case Hash.value elementType of
                Mono.MInt ->
                    "_Int"

                Mono.MFloat ->
                    "_Float"

                Mono.MChar ->
                    "_Char"

                _ ->
                    ""

        _ ->
            ""


{-| Returns the result type to put in the key of a saturated call of the kernel
`home.name`, given the result type `abiResultType` in the kernel's own type and
the call's result type `callResultType`.

It is `callResultType` in two cases:

  - The variant is chosen by the element type of the array or list the kernel
    returns, as for `JsArray.map`, `initialize`, `indexedMap` and
    `initializeFromList` and for `List.map2` to `map5`, and the two types have
    the same ABI type. The call's type can name an element type that is a type
    variable in the kernel's.
  - The kernel is one of `selectsByResult`, `abiResultType` is a boxed type
    variable, and `callResultType` is an Int, a Float, a Char or a `number`
    variable. The key is then that of the variant which returns the value raw,
    such as `Eco_Kernel_Crash_crash_Int` with the result `i64`.

Otherwise it is `abiResultType`.

-}
callInstanceResultType : String -> String -> Mono.MonoType -> Mono.MonoType -> Mono.MonoType
callInstanceResultType home name abiResultType callResultType =
    let
        selectsByElement : Bool
        selectsByElement =
            (home
                == "JsArray"
                && (name == "map" || name == "initialize" || name == "indexedMap" || name == "initializeFromList")
            )
                || (home == "List" && (name == "map2" || name == "map3" || name == "map4" || name == "map5"))
    in
    if selectsByElement && Types.monoTypeToAbi callResultType == Types.monoTypeToAbi abiResultType then
        callResultType

    else if selectsByResult home name && isBoxedVar abiResultType && primitiveSuffix callResultType /= "" then
        callResultType

    else
        abiResultType


{-| Returns the argument types to put in the key of a call of the kernel instance
`key`, given the types `callArgTypes` of the arguments the call passes.

Where the kernel's variant can be chosen by an argument, a parameter that is a
boxed type variable in `key` gets the type of the call's argument if that is an
Int, a Float, a Char or a `number` variable, so that the call can pass it raw.
This is done only if the call has as many arguments as `key` has and the new types
select a variant. Otherwise the result is `key.argTypes`, unchanged.

-}
callInstanceArgTypes : KernelInstanceKey -> List Mono.MonoType -> List Mono.MonoType
callInstanceArgTypes key callArgTypes =
    let
        refine : Mono.MonoType -> Mono.MonoType -> Mono.MonoType
        refine abiT argT =
            if isBoxedVar abiT && primitiveSuffix argT /= "" then
                argT

            else
                abiT

        refined : List Mono.MonoType
        refined =
            List.map2 refine key.argTypes callArgTypes

        root : String
        root =
            key.prefix ++ "_Kernel_" ++ key.home ++ "_" ++ key.name
    in
    if
        selectsByArgument key.home key.name
            && (List.length key.argTypes == List.length callArgTypes)
            && (refined /= key.argTypes)
            && (kernelInstanceSymbol { key | argTypes = refined } /= root)
    then
        refined

    else
        key.argTypes


{-| Returns the suffix of a primitive type: `"_Int"` for Int (and a `number`
variable, whose ABI is `i64`), `"_Float"` for Float, `"_Char"` for Char, and
`""` for any other type.
-}
primitiveSuffix : Mono.MonoType -> String
primitiveSuffix t =
    case t of
        Mono.MInt ->
            "_Int"

        Mono.MVar _ Mono.CNumber ->
            "_Int"

        Mono.MFloat ->
            "_Float"

        Mono.MChar ->
            "_Char"

        _ ->
            ""


{-| Returns whether `t` is a boxed type variable (`CEcoValue`).
-}
isBoxedVar : Mono.MonoType -> Bool
isBoxedVar t =
    case t of
        Mono.MVar _ Mono.CEcoValue ->
            True

        _ ->
            False


{-| Returns whether the variant of the kernel `home.name` is chosen by the type of
its whole result, and not by the type of the elements in it.
-}
selectsByResult : String -> String -> Bool
selectsByResult home name =
    List.member ( home, name ) [ ( "Crash", "crash" ), ( "Debug", "todo" ), ( "Dynamic", "unsafeValue" ) ]


{-| Returns whether `callInstanceArgTypes` may replace argument types for the kernel
`home.name`. It may for the kernels in `Abi.suffixSelectingKernels` that are not in
`Abi.boxedAbiKernels`, and for a few more, listed here, that are in neither.
-}
selectsByArgument : String -> String -> Bool
selectsByArgument home name =
    (EverySet.member Abi.comparePair ( home, name ) Abi.suffixSelectingKernels
        && not (EverySet.member Abi.comparePair ( home, name ) Abi.boxedAbiKernels)
    )
        || List.member ( home, name )
            [ ( "Platform", "leaf" )
            , ( "FNV", "hashed" )
            , ( "Json", "addEntry" )
            , ( "Stream", "write" )
            , ( "Stream", "enqueue" )
            , ( "Stream", "custom" )
            ]
