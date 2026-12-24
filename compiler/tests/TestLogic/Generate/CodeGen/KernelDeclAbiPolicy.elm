module TestLogic.Generate.CodeGen.KernelDeclAbiPolicy exposing (expectKernelDeclAbiPolicy)

{-| A kernel is a function implemented by the runtime rather than in Elm, and
the generated MLIR declares kernels as top-level `func.func` ops marked
`is_kernel`. The compiler alone decides the types on those declarations, and the
lowering to LLVM takes them as they are, so a wrong one would call the runtime's
function with values in the wrong form. This module checks the types against the
backend ABI policy.

`Compiler.GenerateMlir.KernelAbi.kernelBackendAbiPolicy` is `ElmDerived` for
every kernel: each parameter and the result get `Types.monoTypeToAbi` of their
Mono type. That function yields `i64` (Int, or a `number` type variable), `f64`
(Float), `i32` (Char) or `!eco.value` (any other type, Bool included). So
`expectKernelDeclAbiPolicy` compiles a source module to MLIR, takes every
top-level `func.func` whose `is_kernel` attribute is true, whatever its symbol
prefix (`Elm_Kernel_`, `Eco_Kernel_` or another), and reports a declaration

  - that has no `function_type` attribute, or one that is not a function type,
  - whose function type does not have exactly one result,
  - with a parameter or result type outside `i64`, `f64`, `i32` and
    `!eco.value` (an `i1` Bool, for instance), or
  - whose symbol carries one of the per-instance primitive suffixes `_Int`,
    `_Float` or `_Char` that `KernelAbi.kernelInstanceSymbol` adds, but has
    neither a parameter nor a result of the matching primitive type `i64`,
    `f64` or `i32`. A parameter suffix is chosen because one of the instance's
    parameters is that primitive, and `ElmDerived` must then type that
    parameter unboxed; a result suffix (`Crash.crash`, `Debug.todo`,
    `Dynamic.unsafeValue`) because the call's result is, and the result must
    then be unboxed. The one exception is the element suffix of some kernels
    that build an array or a list (`JsArray.map`, `initialize`, `indexedMap`
    and `initializeFromList`, `List.map2` to `map5`): it names the element type
    of what they build, not a parameter, so it is stripped first and the rest
    of the symbol checked the same way (`initialize_Int_Float` still needs its
    `i64`).

Among what is not tested: which parameter the suffix refers to, or whether it
refers to the result; the element suffix that is stripped; that an
unsuffixed kernel's types match the Mono types at its call sites (that is
`KernelDeclInstanceConsistency`), and the LLVM lowering of the declarations.

@docs expectKernelDeclAbiPolicy

-}

import Compiler.GenerateMlir.KernelAbi exposing (KernelBackendAbiPolicy(..), kernelBackendAbiPolicy)
import Compiler.IR.Source as Src
import Expect exposing (Expectation)
import Mlir.Mlir exposing (MlirModule, MlirOp, MlirType(..))
import TestLogic.Generate.CodeGen.Invariants
    exposing
        ( Violation
        , getBoolAttr
        , getStringAttr
        , getTypeAttr
        , violationsToExpectation
        )
import TestLogic.TestPipeline exposing (runToMlir)


{-| Returns an expectation that compiles `srcModule` to MLIR and checks the
type of each top-level kernel declaration against the `ElmDerived` policy, as
described in the module documentation.

It fails when compilation fails or when any kernel declaration is reported.

-}
expectKernelDeclAbiPolicy : Src.Module -> Expectation
expectKernelDeclAbiPolicy srcModule =
    case runToMlir srcModule of
        Err err ->
            Expect.fail ("Compilation failed: " ++ err)

        Ok { mlirModule } ->
            violationsToExpectation (checkKernelDeclAbiPolicy mlirModule)


{-| Returns the policy violations of the top-level `func.func` ops in
`mlirModule` whose `is_kernel` attribute is true.
-}
checkKernelDeclAbiPolicy : MlirModule -> List Violation
checkKernelDeclAbiPolicy mlirModule =
    let
        funcOps =
            List.filter (\op -> op.name == "func.func") mlirModule.body

        kernelFuncOps =
            List.filter (\op -> getBoolAttr "is_kernel" op == Just True) funcOps
    in
    List.concatMap checkKernelFunc kernelFuncOps


{-| Returns the violation, if any, of one kernel declaration, as a list of at
most one. The case on `kernelBackendAbiPolicy` is there so that adding a second
policy stops this module compiling until its rules are revisited.
-}
checkKernelFunc : MlirOp -> List Violation
checkKernelFunc op =
    let
        symName =
            getStringAttr "sym_name" op |> Maybe.withDefault "<no sym_name>"

        violation msg =
            [ { opId = op.id, opName = op.name, message = symName ++ ": " ++ msg } ]
    in
    case kernelBackendAbiPolicy of
        ElmDerived ->
            case getTypeAttr "function_type" op of
                Just (FunctionType { inputs, results }) ->
                    case results of
                        [ result ] ->
                            let
                                badTypes =
                                    List.filter (not << isElmDerivedAbiType) (inputs ++ [ result ])
                            in
                            if not (List.isEmpty badTypes) then
                                violation
                                    ("kernel ABI type(s) "
                                        ++ String.join ", " (List.map typeToString badTypes)
                                        ++ " are not produced by monoTypeToAbi (expected i64, f64, i32 or !eco.value)"
                                    )

                            else
                                case suffixPrimitive (stripElementSuffix symName) of
                                    Just ( suffix, prim ) ->
                                        if List.member prim inputs || result == prim then
                                            []

                                        else
                                            violation
                                                ("per-instance suffix "
                                                    ++ suffix
                                                    ++ " but no "
                                                    ++ typeToString prim
                                                    ++ " parameter in ("
                                                    ++ String.join ", " (List.map typeToString inputs)
                                                    ++ ") and no "
                                                    ++ typeToString prim
                                                    ++ " result"
                                                )

                                    Nothing ->
                                        []

                        _ ->
                            violation ("expected exactly one result, got " ++ String.fromInt (List.length results))

                Just other ->
                    violation ("function_type is not a function type: " ++ typeToString other)

                Nothing ->
                    violation "missing function_type attribute"


{-| Returns whether `t` is a type that `Types.monoTypeToAbi` can give.
-}
isElmDerivedAbiType : MlirType -> Bool
isElmDerivedAbiType t =
    case t of
        I64 ->
            True

        F64 ->
            True

        I32 ->
            True

        NamedStruct "eco.value" ->
            True

        _ ->
            False


{-| Returns `symName` without its trailing element suffix (`_Int`, `_Float` or
`_Char`) when what precedes it is one of the kernels whose variant the element
type of the array or list they build selects, and `symName` unchanged
otherwise. `Elm_Kernel_JsArray_initialize_Int_Float` gives
`Elm_Kernel_JsArray_initialize_Int`, and `Elm_Kernel_List_map2_Int` gives
`Elm_Kernel_List_map2`.
-}
stripElementSuffix : String -> String
stripElementSuffix symName =
    let
        elementSelected : List String
        elementSelected =
            [ "_JsArray_map"
            , "_JsArray_initialize_Int"
            , "_JsArray_indexedMap_Int"
            , "_JsArray_initializeFromList_Int"
            , "_List_map2"
            , "_List_map3"
            , "_List_map4"
            , "_List_map5"
            ]

        strip : String -> Maybe String
        strip suffix =
            if String.endsWith suffix symName then
                let
                    root =
                        String.dropRight (String.length suffix) symName
                in
                if List.any (\k -> String.endsWith k root) elementSelected then
                    Just root

                else
                    Nothing

            else
                Nothing
    in
    case List.filterMap strip [ "_Int", "_Float", "_Char" ] of
        root :: _ ->
            root

        [] ->
            symName


{-| Returns the per-instance primitive suffix of a kernel symbol and the MLIR
type it stands for, so `Elm_Kernel_Utils_compare_Int` gives `( "_Int", I64 )`.
-}
suffixPrimitive : String -> Maybe ( String, MlirType )
suffixPrimitive symName =
    if String.endsWith "_Int" symName then
        Just ( "_Int", I64 )

    else if String.endsWith "_Float" symName then
        Just ( "_Float", F64 )

    else if String.endsWith "_Char" symName then
        Just ( "_Char", I32 )

    else
        Nothing


{-| Returns a short text form of `t` for failure messages. A named struct is
written with its leading `!`, and every function type as `function`.
-}
typeToString : MlirType -> String
typeToString t =
    case t of
        I1 ->
            "i1"

        I8 ->
            "i8"

        I32 ->
            "i32"

        I64 ->
            "i64"

        F64 ->
            "f64"

        NamedStruct name ->
            "!" ++ name

        FunctionType _ ->
            "function"

        IndexType ->
            "index"

        SignedIntegerType w ->
            "si" ++ String.fromInt w
