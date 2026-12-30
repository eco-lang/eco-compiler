module Compiler.GenerateMlir.KernelAbiTest exposing (suite)

{-| Generated code usually calls a kernel, a function implemented outside Elm, by a
symbol and with argument and result types that `Compiler.GenerateMlir.KernelAbi` chooses.
A wrong choice calls the wrong function, or passes a value in a form the function
does not expect. These tests pin the choice for the cases below.

A use of a kernel is described by a key: a prefix (`"Elm"` for `Elm.Kernel.*`,
`"Eco"` for `Eco.Kernel.*`), the kernel's home module and name, and the
monomorphic types of its arguments and result. `deriveKernelInstanceAbi` turns the
key into a symbol and the MLIR types used at the call, the _ABI types_. The symbol is
`<prefix>_Kernel_<home>_<name>`, called the root symbol here, with a suffix such as
`_Int` added when a variant of the kernel is chosen. An ABI type is `i64` for `Int`,
`f64` for `Float`, `i32` for `Char`, and `!eco.value` for the other types whose ABI
type these tests check. A value passed as `!eco.value` is called boxed here, and one
passed as `i64`, `f64` or `i32` unboxed.

`callInstanceResultType` and `callInstanceArgTypes` decide which types go into the
key of a call, given the types in the kernel's own type and those at the call.

The fixture is hand-built keys; nothing is compiled. `Mono.MUnit` often stands in for
an array, a function or another value whose exact type does not matter to the test,
since its ABI type is `!eco.value` too. In the first list below a test compares the
whole result, symbol and ABI types, unless the entry says that it checks the symbol
only.

What the tests of `deriveKernelInstanceAbi` establish:

  - `Utils.compare` at two `Int`s, two `Float`s or two `Char`s gets the `_Int`,
    `_Float` or `_Char` symbol with both arguments unboxed, and at two
    `String`s or two `List Int`s gets the root symbol with both arguments
    boxed. Its `Order` result is boxed in all five cases.
  - `Utils.equal` at two `Int`s gets `_Int` with `i64` arguments and a boxed
    `Bool` result; at two `String`s it gets the root symbol, all boxed.
  - `JsArray.appendN` with an `Int` first argument gets `_Int`, with that
    argument `i64` and the other two boxed.
  - `Utils.append` at two `String`s gets the root symbol, all boxed.
  - `List.cons` with an `Int` head gets `_Int`, with the head `i64` and the
    `List Int` tail boxed; with a `String` head it gets the root symbol, all
    boxed.
  - `String.fromNumber` and `Json.wrap` at an `Int` get `_Int` with an `i64`
    argument and a boxed result.
  - `JsArray.unsafeSet` with a `Float` element gets `_Float`, with the `Int`
    index `i64` and the element `f64`; with a `String` element it gets the
    root symbol but the index is still `i64`.
  - `Basics.add`, `sub`, `mul` and `pow` at two `Int`s or two `Float`s get the
    `_Int` or `_Float` symbol, with arguments and result `i64` or `f64`.
  - `Basics.modBy` at two `Int`s keeps the root symbol while its arguments and
    result are all `i64`.
  - `MVar.put` with prefix `"Eco"`, an `Int` first argument and an `Int`,
    `Float` or `Char` value gets the `_Int`, `_Float` or `_Char` symbol, with
    the first argument `i64` and the value unboxed. With a `String` value it
    gets the root symbol, the first argument still `i64`. With a `()` value
    only the symbol is checked, `Eco_Kernel_MVar_put`.
  - The `JsArray` functions that build an array take a suffix from its element
    type: `map` gets `map_Int` for an array of `Int`, and `initialize` gets
    `initialize_Int_Float` for one of `Float`. By symbol only, `indexedMap` gets
    `indexedMap_Int_Char` for one of `Char`, `initializeFromList` gets
    `initializeFromList_Int_Int` for a pair whose array is of `Int`, `map` keeps
    the root symbol for an array of `String`, and `initialize` gets
    `initialize_Int` when its result type is not an array of a primitive.
  - `List.map2` gets `map2_Int` when it returns a `List Int`, all boxed. By symbol
    only, `map5` gets `map5_Char` for a `List Char` and `map3` keeps the root
    symbol for a `List String`.
  - `Scheduler.succeed` at an `Int`, `Scheduler.fail` at a `Char` and
    `Json.succeed` at a `Float` get the variant for that type, with the argument
    unboxed and the result boxed. By symbol only, `Json.decodeNull` at an `Int`
    gets `_Int` and `Json.succeed` at a `String` the root symbol.
  - `Crash.crash`, with prefix `"Eco"`, at an `Int`, `Float` or `Char` result
    gets `_Int`, `_Float` or `_Char` with that result unboxed and the message
    boxed; at a `String` result it keeps the root symbol, all boxed.

What the tests of the two functions for the types of a call establish:

  - `callInstanceResultType` returns the call's result type for `JsArray.map`
    and `List.map4`, and for `Crash.crash` when the kernel's result is a boxed
    type variable and the call's is an `Int`. It returns the kernel's result
    type for `Crash.crash` at a `String`, and for `Debug.log`.
  - `callInstanceArgTypes` replaces the boxed type variable that
    `Scheduler.succeed` takes by the call's `Int`, and the key with that type gets
    `succeed_Int` with an `i64` argument. It returns the key's own argument types
    for `Scheduler.succeed` given a `String`, for `List.map2`, whose variants take
    boxed arguments, and for `Basics.add` at a `number` variable.

Among what is not tested: `Utils.notEqual`, `lt`, `le`, `gt` and `ge`; `JsArray.push`,
`unsafeGet` and `slice`; `Debug.todo`; the `Platform`, `FNV`, `Stream` and `Dynamic`
kernels that have variants; and whether the runtime defines the symbols.

-}

import Compiler.Core.Id as Id
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.GenerateMlir.KernelAbi as KernelAbi
import Compiler.IR.Mono as Mono
import Expect
import Mlir.Mlir as Mlir
import Test exposing (Test, describe, test)


{-| The kernel ABI tests, in groups by the kernels they cover. The outer label
names `Compiler.Monomorphize.KernelAbi`, but the module under test is
`Compiler.GenerateMlir.KernelAbi`.
-}
suite : Test
suite =
    describe "Compiler.Monomorphize.KernelAbi"
        [ describe "deriveKernelInstanceAbi for Utils.compare"
            [ test "Int instantiation selects the _Int variant with i64 ABI" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi (utilsCompareKey [ Mono.MInt, Mono.MInt ])
                    in
                    Expect.equal
                        { symbolName = "Elm_Kernel_Utils_compare_Int"
                        , abiArgTypes = [ ecoInt, ecoInt ]
                        , abiResultType = ecoValue
                        }
                        abi
            , test "Float instantiation selects the _Float variant with f64 ABI" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi (utilsCompareKey [ Mono.MFloat, Mono.MFloat ])
                    in
                    Expect.equal
                        { symbolName = "Elm_Kernel_Utils_compare_Float"
                        , abiArgTypes = [ ecoFloat, ecoFloat ]
                        , abiResultType = ecoValue
                        }
                        abi
            , test "Char instantiation selects the _Char variant with i32 ABI" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi (utilsCompareKey [ Mono.MChar, Mono.MChar ])
                    in
                    Expect.equal
                        { symbolName = "Elm_Kernel_Utils_compare_Char"
                        , abiArgTypes = [ ecoChar, ecoChar ]
                        , abiResultType = ecoValue
                        }
                        abi
            , test "String instantiation falls back to the boxed root symbol" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi (utilsCompareKey [ Mono.MString, Mono.MString ])
                    in
                    Expect.equal
                        { symbolName = "Elm_Kernel_Utils_compare"
                        , abiArgTypes = [ ecoValue, ecoValue ]
                        , abiResultType = ecoValue
                        }
                        abi
            , test "List instantiation falls back to the boxed root symbol" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi
                                (utilsCompareKey [ Mono.mList Mono.MInt, Mono.mList Mono.MInt ])
                    in
                    Expect.equal
                        { symbolName = "Elm_Kernel_Utils_compare"
                        , abiArgTypes = [ ecoValue, ecoValue ]
                        , abiResultType = ecoValue
                        }
                        abi
            ]
        , describe "deriveKernelInstanceAbi for Phase C migrated kernels"
            [ test "Utils.equal on Int args selects _Int variant with i64 ABI" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi
                                { prefix = "Elm"
                                , home = "Utils"
                                , name = "equal"
                                , argTypes = [ Mono.MInt, Mono.MInt ]
                                , resultType = boolType
                                }
                    in
                    Expect.equal
                        { symbolName = "Elm_Kernel_Utils_equal_Int"
                        , abiArgTypes = [ ecoInt, ecoInt ]
                        , abiResultType = ecoValue
                        }
                        abi
            , test "Utils.equal on String args falls back to boxed root" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi
                                { prefix = "Elm"
                                , home = "Utils"
                                , name = "equal"
                                , argTypes = [ Mono.MString, Mono.MString ]
                                , resultType = boolType
                                }
                    in
                    Expect.equal
                        { symbolName = "Elm_Kernel_Utils_equal"
                        , abiArgTypes = [ ecoValue, ecoValue ]
                        , abiResultType = ecoValue
                        }
                        abi
            , test "JsArray.appendN selects _Int variant with typed Int index" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi
                                { prefix = "Elm"
                                , home = "JsArray"
                                , name = "appendN"
                                , argTypes = [ Mono.MInt, Mono.MUnit, Mono.MUnit ]
                                , resultType = Mono.MUnit
                                }
                    in
                    Expect.equal
                        { symbolName = "Elm_Kernel_JsArray_appendN_Int"
                        , abiArgTypes = [ ecoInt, ecoValue, ecoValue ]
                        , abiResultType = ecoValue
                        }
                        abi
            , test "Utils.append on String args gets the root symbol and all-!eco.value ABI" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi
                                { prefix = "Elm"
                                , home = "Utils"
                                , name = "append"
                                , argTypes = [ Mono.MString, Mono.MString ]
                                , resultType = Mono.MString
                                }
                    in
                    Expect.equal
                        { symbolName = "Elm_Kernel_Utils_append"
                        , abiArgTypes = [ ecoValue, ecoValue ]
                        , abiResultType = ecoValue
                        }
                        abi
            , test "List.cons selects _Int variant on primitive head" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi
                                { prefix = "Elm"
                                , home = "List"
                                , name = "cons"
                                , argTypes = [ Mono.MInt, Mono.mList Mono.MInt ]
                                , resultType = Mono.mList Mono.MInt
                                }
                    in
                    Expect.equal
                        { symbolName = "Elm_Kernel_List_cons_Int"
                        , abiArgTypes = [ ecoInt, ecoValue ]
                        , abiResultType = ecoValue
                        }
                        abi
            , test "List.cons on String head falls back to boxed root" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi
                                { prefix = "Elm"
                                , home = "List"
                                , name = "cons"
                                , argTypes = [ Mono.MString, Mono.mList Mono.MString ]
                                , resultType = Mono.mList Mono.MString
                                }
                    in
                    Expect.equal
                        { symbolName = "Elm_Kernel_List_cons"
                        , abiArgTypes = [ ecoValue, ecoValue ]
                        , abiResultType = ecoValue
                        }
                        abi
            , test "String.fromNumber selects _Int variant on Int" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi
                                { prefix = "Elm"
                                , home = "String"
                                , name = "fromNumber"
                                , argTypes = [ Mono.MInt ]
                                , resultType = Mono.MString
                                }
                    in
                    Expect.equal
                        { symbolName = "Elm_Kernel_String_fromNumber_Int"
                        , abiArgTypes = [ ecoInt ]
                        , abiResultType = ecoValue
                        }
                        abi
            , test "Json.wrap on Int selects _Int variant" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi
                                { prefix = "Elm"
                                , home = "Json"
                                , name = "wrap"
                                , argTypes = [ Mono.MInt ]
                                , resultType = Mono.MUnit
                                }
                    in
                    Expect.equal
                        { symbolName = "Elm_Kernel_Json_wrap_Int"
                        , abiArgTypes = [ ecoInt ]
                        , abiResultType = ecoValue
                        }
                        abi
            , test "JsArray.unsafeSet selects _Float variant for Float element" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi
                                { prefix = "Elm"
                                , home = "JsArray"
                                , name = "unsafeSet"
                                , argTypes = [ Mono.MInt, Mono.MFloat, Mono.MUnit ]
                                , resultType = Mono.MUnit
                                }
                    in
                    Expect.equal
                        { symbolName = "Elm_Kernel_JsArray_unsafeSet_Float"
                        , abiArgTypes = [ ecoInt, ecoFloat, ecoValue ]
                        , abiResultType = ecoValue
                        }
                        abi
            , test "JsArray.unsafeSet on String element keeps typed Int index but boxed element" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi
                                { prefix = "Elm"
                                , home = "JsArray"
                                , name = "unsafeSet"
                                , argTypes = [ Mono.MInt, Mono.MString, Mono.MUnit ]
                                , resultType = Mono.MUnit
                                }
                    in
                    Expect.equal
                        { symbolName = "Elm_Kernel_JsArray_unsafeSet"
                        , abiArgTypes = [ ecoInt, ecoValue, ecoValue ]
                        , abiResultType = ecoValue
                        }
                        abi
            ]
        , describe "deriveKernelInstanceAbi for Phase E.2 Basics arithmetic"
            [ test "Basics.add on Int selects _Int variant with i64 ABI" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi (basicsBinopKey "add" Mono.MInt)
                    in
                    Expect.equal
                        { symbolName = "Elm_Kernel_Basics_add_Int"
                        , abiArgTypes = [ ecoInt, ecoInt ]
                        , abiResultType = ecoInt
                        }
                        abi
            , test "Basics.add on Float selects _Float variant with f64 ABI" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi (basicsBinopKey "add" Mono.MFloat)
                    in
                    Expect.equal
                        { symbolName = "Elm_Kernel_Basics_add_Float"
                        , abiArgTypes = [ ecoFloat, ecoFloat ]
                        , abiResultType = ecoFloat
                        }
                        abi
            , test "Basics.sub on Int selects _Int variant with i64 ABI" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi (basicsBinopKey "sub" Mono.MInt)
                    in
                    Expect.equal
                        { symbolName = "Elm_Kernel_Basics_sub_Int"
                        , abiArgTypes = [ ecoInt, ecoInt ]
                        , abiResultType = ecoInt
                        }
                        abi
            , test "Basics.sub on Float selects _Float variant with f64 ABI" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi (basicsBinopKey "sub" Mono.MFloat)
                    in
                    Expect.equal
                        { symbolName = "Elm_Kernel_Basics_sub_Float"
                        , abiArgTypes = [ ecoFloat, ecoFloat ]
                        , abiResultType = ecoFloat
                        }
                        abi
            , test "Basics.mul on Int selects _Int variant with i64 ABI" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi (basicsBinopKey "mul" Mono.MInt)
                    in
                    Expect.equal
                        { symbolName = "Elm_Kernel_Basics_mul_Int"
                        , abiArgTypes = [ ecoInt, ecoInt ]
                        , abiResultType = ecoInt
                        }
                        abi
            , test "Basics.mul on Float selects _Float variant with f64 ABI" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi (basicsBinopKey "mul" Mono.MFloat)
                    in
                    Expect.equal
                        { symbolName = "Elm_Kernel_Basics_mul_Float"
                        , abiArgTypes = [ ecoFloat, ecoFloat ]
                        , abiResultType = ecoFloat
                        }
                        abi
            , test "Basics.pow on Int selects _Int variant with i64 ABI" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi (basicsBinopKey "pow" Mono.MInt)
                    in
                    Expect.equal
                        { symbolName = "Elm_Kernel_Basics_pow_Int"
                        , abiArgTypes = [ ecoInt, ecoInt ]
                        , abiResultType = ecoInt
                        }
                        abi
            , test "Basics.pow on Float selects _Float variant with f64 ABI" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi (basicsBinopKey "pow" Mono.MFloat)
                    in
                    Expect.equal
                        { symbolName = "Elm_Kernel_Basics_pow_Float"
                        , abiArgTypes = [ ecoFloat, ecoFloat ]
                        , abiResultType = ecoFloat
                        }
                        abi
            ]
        , describe "deriveKernelInstanceAbi for ElmDerived monomorphic kernels"
            [ test "Basics.modBy keeps i64 ABI on its concrete signature" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi
                                { prefix = "Elm"
                                , home = "Basics"
                                , name = "modBy"
                                , argTypes = [ Mono.MInt, Mono.MInt ]
                                , resultType = Mono.MInt
                                }
                    in
                    Expect.equal
                        { symbolName = "Elm_Kernel_Basics_modBy"
                        , abiArgTypes = [ ecoInt, ecoInt ]
                        , abiResultType = ecoInt
                        }
                        abi
            ]
        , describe "deriveKernelInstanceAbi honours the user-package prefix"
            [ test "Eco.Kernel.MVar.put uses Eco_Kernel_ prefix" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi
                                { prefix = "Eco"
                                , home = "MVar"
                                , name = "put"
                                , argTypes = [ Mono.MInt, Mono.MUnit ]
                                , resultType = Mono.MUnit
                                }
                    in
                    Expect.equal "Eco_Kernel_MVar_put" abi.symbolName
            ]
        , describe "deriveKernelInstanceAbi for Eco.Kernel.MVar.put"
            [ test "Int value selects the _Int variant with i64 ABI on the value axis" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi (mvarPutKey [ Mono.MInt, Mono.MInt ])
                    in
                    Expect.equal
                        { symbolName = "Eco_Kernel_MVar_put_Int"
                        , abiArgTypes = [ ecoInt, ecoInt ]
                        , abiResultType = ecoValue
                        }
                        abi
            , test "Float value selects the _Float variant with f64 ABI on the value axis" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi (mvarPutKey [ Mono.MInt, Mono.MFloat ])
                    in
                    Expect.equal
                        { symbolName = "Eco_Kernel_MVar_put_Float"
                        , abiArgTypes = [ ecoInt, ecoFloat ]
                        , abiResultType = ecoValue
                        }
                        abi
            , test "Char value selects the _Char variant with i32 ABI on the value axis" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi (mvarPutKey [ Mono.MInt, Mono.MChar ])
                    in
                    Expect.equal
                        { symbolName = "Eco_Kernel_MVar_put_Char"
                        , abiArgTypes = [ ecoInt, ecoChar ]
                        , abiResultType = ecoValue
                        }
                        abi
            , test "String value falls back to the boxed root symbol" <|
                \_ ->
                    let
                        abi =
                            KernelAbi.deriveKernelInstanceAbi (mvarPutKey [ Mono.MInt, Mono.MString ])
                    in
                    Expect.equal
                        { symbolName = "Eco_Kernel_MVar_put"
                        , abiArgTypes = [ ecoInt, ecoValue ]
                        , abiResultType = ecoValue
                        }
                        abi
            ]
        , describe "deriveKernelInstanceAbi for the JsArray builders (element suffix from the result)"
            [ test "JsArray.map to an Array Int selects map_Int" <|
                \_ ->
                    Expect.equal
                        { symbolName = "Elm_Kernel_JsArray_map_Int"
                        , abiArgTypes = [ ecoValue, ecoValue ]
                        , abiResultType = ecoValue
                        }
                        (KernelAbi.deriveKernelInstanceAbi
                            (jsArrayKey "map" [ Mono.MUnit, Mono.MUnit ] (jsArrayOf Mono.MInt))
                        )
            , test "JsArray.map to an Array String keeps the root symbol" <|
                \_ ->
                    Expect.equal "Elm_Kernel_JsArray_map"
                        (KernelAbi.deriveKernelInstanceAbi
                            (jsArrayKey "map" [ Mono.MUnit, Mono.MUnit ] (jsArrayOf Mono.MString))
                        ).symbolName
            , test "JsArray.initialize to an Array Float selects initialize_Int_Float" <|
                \_ ->
                    Expect.equal
                        { symbolName = "Elm_Kernel_JsArray_initialize_Int_Float"
                        , abiArgTypes = [ ecoInt, ecoInt, ecoValue ]
                        , abiResultType = ecoValue
                        }
                        (KernelAbi.deriveKernelInstanceAbi
                            (jsArrayKey "initialize" [ Mono.MInt, Mono.MInt, Mono.MUnit ] (jsArrayOf Mono.MFloat))
                        )
            , test "JsArray.initialize with a boxed element keeps initialize_Int" <|
                \_ ->
                    Expect.equal "Elm_Kernel_JsArray_initialize_Int"
                        (KernelAbi.deriveKernelInstanceAbi
                            (jsArrayKey "initialize" [ Mono.MInt, Mono.MInt, Mono.MUnit ] Mono.MUnit)
                        ).symbolName
            , test "JsArray.indexedMap to an Array Char selects indexedMap_Int_Char" <|
                \_ ->
                    Expect.equal "Elm_Kernel_JsArray_indexedMap_Int_Char"
                        (KernelAbi.deriveKernelInstanceAbi
                            (jsArrayKey "indexedMap" [ Mono.MUnit, Mono.MInt, Mono.MUnit ] (jsArrayOf Mono.MChar))
                        ).symbolName
            , test "JsArray.initializeFromList takes the element from the pair's array" <|
                \_ ->
                    Expect.equal "Elm_Kernel_JsArray_initializeFromList_Int_Int"
                        (KernelAbi.deriveKernelInstanceAbi
                            (jsArrayKey "initializeFromList"
                                [ Mono.MInt, Mono.MUnit ]
                                (Mono.mTuple (Mono.T2 (jsArrayOf Mono.MInt) (Mono.mList Mono.MInt)))
                            )
                        ).symbolName
            , test "callInstanceResultType keys a JsArray builder by the call's own result" <|
                \_ ->
                    Expect.equal (jsArrayOf Mono.MInt)
                        (KernelAbi.callInstanceResultType "JsArray" "map" Mono.MUnit (jsArrayOf Mono.MInt))
            , test "List.map2 to a List Int selects map2_Int" <|
                \_ ->
                    Expect.equal
                        { symbolName = "Elm_Kernel_List_map2_Int"
                        , abiArgTypes = [ ecoValue, ecoValue, ecoValue ]
                        , abiResultType = ecoValue
                        }
                        (KernelAbi.deriveKernelInstanceAbi
                            (listMapKey "map2" 2 (Mono.mList Mono.MInt))
                        )
            , test "List.map5 to a List Char selects map5_Char" <|
                \_ ->
                    Expect.equal "Elm_Kernel_List_map5_Char"
                        (KernelAbi.deriveKernelInstanceAbi
                            (listMapKey "map5" 5 (Mono.mList Mono.MChar))
                        ).symbolName
            , test "List.map3 to a List String keeps the root symbol" <|
                \_ ->
                    Expect.equal "Elm_Kernel_List_map3"
                        (KernelAbi.deriveKernelInstanceAbi
                            (listMapKey "map3" 3 (Mono.mList Mono.MString))
                        ).symbolName
            , test "callInstanceResultType keys List.map4 by the call's own result" <|
                \_ ->
                    Expect.equal (Mono.mList Mono.MFloat)
                        (KernelAbi.callInstanceResultType "List" "map4" (Mono.mList Mono.MUnit) (Mono.mList Mono.MFloat))
            , test "callInstanceResultType keeps the ABI result for other kernels" <|
                \_ ->
                    Expect.equal Mono.MUnit
                        (KernelAbi.callInstanceResultType "Debug" "log" Mono.MUnit Mono.MInt)
            ]
        , describe "deriveKernelInstanceAbi for the raw-payload Task and Decoder kernels (G3)"
            [ test "Scheduler.succeed at Int selects _Int with an i64 argument" <|
                \_ ->
                    Expect.equal
                        { symbolName = "Elm_Kernel_Scheduler_succeed_Int", abiArgTypes = [ ecoInt ], abiResultType = ecoValue }
                        (KernelAbi.deriveKernelInstanceAbi (payloadKey "Scheduler" "succeed" Mono.MInt))
            , test "Scheduler.fail at Char selects _Char with an i32 argument" <|
                \_ ->
                    Expect.equal
                        { symbolName = "Elm_Kernel_Scheduler_fail_Char", abiArgTypes = [ ecoChar ], abiResultType = ecoValue }
                        (KernelAbi.deriveKernelInstanceAbi (payloadKey "Scheduler" "fail" Mono.MChar))
            , test "Json.succeed at Float selects _Float with an f64 argument" <|
                \_ ->
                    Expect.equal
                        { symbolName = "Elm_Kernel_Json_succeed_Float", abiArgTypes = [ ecoFloat ], abiResultType = ecoValue }
                        (KernelAbi.deriveKernelInstanceAbi (payloadKey "Json" "succeed" Mono.MFloat))
            , test "Json.decodeNull at Int selects _Int" <|
                \_ ->
                    Expect.equal "Elm_Kernel_Json_decodeNull_Int"
                        (KernelAbi.deriveKernelInstanceAbi (payloadKey "Json" "decodeNull" Mono.MInt)).symbolName
            , test "Json.succeed at String keeps the root symbol" <|
                \_ ->
                    Expect.equal "Elm_Kernel_Json_succeed"
                        (KernelAbi.deriveKernelInstanceAbi (payloadKey "Json" "succeed" Mono.MString)).symbolName
            ]
        , describe "Crash.crash selected by the call's result type (step 2)"
            [ test "crash at Int selects _Int with an i64 result" <|
                \_ ->
                    Expect.equal
                        { symbolName = "Eco_Kernel_Crash_crash_Int", abiArgTypes = [ ecoValue ], abiResultType = ecoInt }
                        (KernelAbi.deriveKernelInstanceAbi (crashKey Mono.MInt))
            , test "crash at Float selects _Float with an f64 result" <|
                \_ ->
                    Expect.equal
                        { symbolName = "Eco_Kernel_Crash_crash_Float", abiArgTypes = [ ecoValue ], abiResultType = ecoFloat }
                        (KernelAbi.deriveKernelInstanceAbi (crashKey Mono.MFloat))
            , test "crash at Char selects _Char with an i32 result" <|
                \_ ->
                    Expect.equal
                        { symbolName = "Eco_Kernel_Crash_crash_Char", abiArgTypes = [ ecoValue ], abiResultType = ecoChar }
                        (KernelAbi.deriveKernelInstanceAbi (crashKey Mono.MChar))
            , test "crash at String keeps the root symbol, all boxed" <|
                \_ ->
                    Expect.equal
                        { symbolName = "Eco_Kernel_Crash_crash", abiArgTypes = [ ecoValue ], abiResultType = ecoValue }
                        (KernelAbi.deriveKernelInstanceAbi (crashKey Mono.MString))
            , test "callInstanceResultType keys crash by a primitive call result" <|
                \_ ->
                    Expect.equal Mono.MInt
                        (KernelAbi.callInstanceResultType "Crash" "crash" boxedVar Mono.MInt)
            , test "callInstanceResultType keeps crash's boxed result at a String call" <|
                \_ ->
                    Expect.equal boxedVar
                        (KernelAbi.callInstanceResultType "Crash" "crash" boxedVar Mono.MString)
            ]
        , describe "callInstanceArgTypes (step 3)"
            [ test "Scheduler.succeed's boxed parameter given an Int is refined to Int" <|
                \_ ->
                    let
                        key =
                            payloadKey "Scheduler" "succeed" boxedVar

                        refined =
                            KernelAbi.callInstanceArgTypes key [ Mono.MInt ]
                    in
                    Expect.equal
                        ( [ Mono.MInt ], "Elm_Kernel_Scheduler_succeed_Int", [ ecoInt ] )
                        ( refined
                        , (KernelAbi.deriveKernelInstanceAbi { key | argTypes = refined }).symbolName
                        , (KernelAbi.deriveKernelInstanceAbi { key | argTypes = refined }).abiArgTypes
                        )
            , test "a String argument leaves Scheduler.succeed's parameter boxed" <|
                \_ ->
                    Expect.equal [ boxedVar ]
                        (KernelAbi.callInstanceArgTypes (payloadKey "Scheduler" "succeed" boxedVar) [ Mono.MString ])
            , test "List.map2 is never refined" <|
                \_ ->
                    let
                        key =
                            { prefix = "Elm", home = "List", name = "map2", argTypes = [ Mono.MUnit, boxedVar, boxedVar ], resultType = Mono.MUnit }
                    in
                    Expect.equal key.argTypes (KernelAbi.callInstanceArgTypes key [ Mono.MUnit, Mono.MInt, Mono.MInt ])
            , test "Basics.add on number variables is never refined" <|
                \_ ->
                    let
                        key =
                            basicsBinopKey "add" numberVar
                    in
                    Expect.equal key.argTypes (KernelAbi.callInstanceArgTypes key [ Mono.MInt, Mono.MInt ])
            ]
        ]



-- HELPERS ----------------------------------------------------------------


{-| Builds the key for elm/core's `Utils.compare` at the argument types `args`,
with an `Order` result.
-}
utilsCompareKey : List Mono.MonoType -> KernelAbi.KernelInstanceKey
utilsCompareKey args =
    { prefix = "Elm"
    , home = "Utils"
    , name = "compare"
    , argTypes = args
    , resultType = orderType
    }


{-| Builds the key for the one-argument kernel `home.name`, which makes a Task or a
decoder, at the payload type `payload`, with a boxed result.
-}
payloadKey : String -> String -> Mono.MonoType -> KernelAbi.KernelInstanceKey
payloadKey home name payload =
    { prefix = "Elm"
    , home = home
    , name = name
    , argTypes = [ payload ]
    , resultType = Mono.MUnit
    }


{-| Builds the key for `Eco.Kernel.Crash.crash`, with prefix `"Eco"`, taking a
String and returning `result`.
-}
crashKey : Mono.MonoType -> KernelAbi.KernelInstanceKey
crashKey result =
    { prefix = "Eco"
    , home = "Crash"
    , name = "crash"
    , argTypes = [ Mono.MString ]
    , resultType = result
    }


{-| A boxed type variable (`CEcoValue`), as a kernel's own type can have where a
call has a concrete type.
-}
boxedVar : Mono.MonoType
boxedVar =
    Mono.MVar (Id.succ TypeIds.firstMVarId) Mono.CEcoValue


{-| A `number` type variable (`CNumber`).
-}
numberVar : Mono.MonoType
numberVar =
    Mono.MVar (Id.succ TypeIds.firstMVarId) Mono.CNumber


{-| Builds the key for `Eco.Kernel.MVar.put`, with prefix `"Eco"`, at the
argument types `args` and with a `()` result.
-}
mvarPutKey : List Mono.MonoType -> KernelAbi.KernelInstanceKey
mvarPutKey args =
    { prefix = "Eco"
    , home = "MVar"
    , name = "put"
    , argTypes = args
    , resultType = Mono.MUnit
    }


{-| Builds the key for the elm/core `Basics` kernel named `opName` taking two
values of `operandType` and returning one.
-}
basicsBinopKey : String -> Mono.MonoType -> KernelAbi.KernelInstanceKey
basicsBinopKey opName operandType =
    { prefix = "Elm"
    , home = "Basics"
    , name = opName
    , argTypes = [ operandType, operandType ]
    , resultType = operandType
    }


{-| Builds the key for the elm/core `JsArray` kernel `name` at the given
argument and result types.
-}
jsArrayKey : String -> List Mono.MonoType -> Mono.MonoType -> KernelAbi.KernelInstanceKey
jsArrayKey name argTypes resultType =
    { prefix = "Elm"
    , home = "JsArray"
    , name = name
    , argTypes = argTypes
    , resultType = resultType
    }


{-| Builds the key for elm/core's `List.<name>`, one of `map2` to `map5`, taking
a closure and `lists` lists (all given as `()`, whose ABI type is
`!eco.value` like a list's) and returning `resultType`.
-}
listMapKey : String -> Int -> Mono.MonoType -> KernelAbi.KernelInstanceKey
listMapKey name lists resultType =
    { prefix = "Elm"
    , home = "List"
    , name = name
    , argTypes = List.repeat (lists + 1) Mono.MUnit
    , resultType = resultType
    }


{-| The monomorphic type of an elm/core `JsArray` of `element`.
-}
jsArrayOf : Mono.MonoType -> Mono.MonoType
jsArrayOf element =
    Mono.mCustom (ModuleName.Canonical ( "elm", "core" ) "Elm.JsArray") "JsArray" [ element ]


{-| The monomorphic type of elm/core's `Order`, the result of `Utils.compare`.
-}
orderType : Mono.MonoType
orderType =
    Mono.mCustom elmCoreBasics "Order" []


{-| The monomorphic type of `Bool`, the result of `Utils.equal`.
-}
boolType : Mono.MonoType
boolType =
    Mono.MBool


{-| The canonical name of elm/core's `Basics` module, the home of `Order`.
-}
elmCoreBasics : ModuleName.Canonical
elmCoreBasics =
    ModuleName.Canonical ( "elm", "core" ) "Basics"


{-| The ABI type of a boxed value, `!eco.value`.
-}
ecoValue : Mlir.MlirType
ecoValue =
    Mlir.NamedStruct "eco.value"


{-| The ABI type of an `Int`, a 64-bit integer.
-}
ecoInt : Mlir.MlirType
ecoInt =
    Mlir.I64


{-| The ABI type of a `Float`, a 64-bit float.
-}
ecoFloat : Mlir.MlirType
ecoFloat =
    Mlir.F64


{-| The ABI type of a `Char`, a 32-bit integer.
-}
ecoChar : Mlir.MlirType
ecoChar =
    Mlir.I32
