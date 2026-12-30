module Compiler.MonoOpt.KernelVisibleTest exposing (suite)

{-| A kernel, a function implemented outside Elm, can build or read a custom value and rely on its
layout. `Compiler.MonoOpt.KernelVisible` says of which types that is so, and the passes that change
representations leave those alone. A type missed here would be laid out one way by the compiler and
read another way by the kernel; a type marked needlessly only loses an optimization.

The answer must follow from the type alone. If it followed from the kernels that a program uses, a
change in one function would change the code of others that never call it.

The tests establish:

  - `isFixed` for a list of types. `Maybe String` and the other types that kernels take in the
    nullable form are not fixed, and neither is any type for being the result of `Bytes.decode`.
  - Each type in `Visibility.kernelOwned` and `Visibility.fixedTypes` is fixed.
  - The set holds a type in a field of a fixed type, but not a `Maybe` there, and not a type in a
    field of a type that is not fixed.
  - `notFixed` finds that type in a field, which is not fixed by itself.
  - `unknownNative` gives an error for a kernel function and for an effect manager that no table
    lists, and none for a listed one, or for a kernel that `Visibility.unlistedKernels` excuses.

-}

import Compiler.Core.Annotation as A
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Kernel.Visibility as Visibility
import Compiler.IR.Mono as Mono
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.MonoOpt.KernelVisible as KernelVisible
import Expect
import Set
import Test exposing (Test, describe, test)


{-| Returns the type `name` of the module that `Visibility` calls `home`, such as `elm/core:Dict`.
-}
typeIn : String -> String -> List Mono.MonoType -> Mono.MonoType
typeIn home name args =
    Mono.mCustom (canonical home) name args


{-| Reads a module's name as `ModuleName.toComparableCanonical` writes it.
-}
canonical : String -> ModuleName.Canonical
canonical home =
    case String.split ":" home |> List.map (String.split "/") of
        [ [ author, project ], [ name ] ] ->
            ModuleName.Canonical ( author, project ) name

        _ ->
            ModuleName.Canonical ( "eco", "example" ) home


{-| Returns the type `name` of the program itself.
-}
own : String -> Mono.MonoType
own name =
    typeIn "eco/example:Main" name []


maybeOf : Mono.MonoType -> Mono.MonoType
maybeOf t =
    typeIn "elm/core:Maybe" "Maybe" [ t ]


resultOf : Mono.MonoType -> Mono.MonoType -> Mono.MonoType
resultOf x a =
    typeIn "elm/core:Result" "Result" [ x, a ]


pair : Mono.MonoType -> Mono.MonoType -> Mono.MonoType
pair a b =
    Mono.mTuple (Mono.T2 a b)


jsonError : Mono.MonoType
jsonError =
    typeIn "elm/json:Json.Decode" "Error" []


{-| The answers of `isFixed`.
-}
answers : List ( String, Mono.MonoType, Bool )
answers =
    [ ( "a type of the program", own "W", False )
    , ( "Dict, whose constructors C++ recognises", typeIn "elm/core:Dict" "Dict" [ Mono.MInt, own "W" ], True )
    , ( "Order", typeIn "elm/core:Basics" "Order" [], True )
    , ( "a name of a fixed type in another module", own "Order", False )
    , ( "Maybe String", maybeOf Mono.MString, False )
    , ( "Maybe ( String, String )", maybeOf (pair Mono.MString Mono.MString), False )
    , ( "Maybe Int, which is never nullable", maybeOf Mono.MInt, False )
    , ( "Maybe of a type of the program", maybeOf (own "W"), False )
    , ( "Maybe ( Char, String ), the result of String.uncons", maybeOf (pair Mono.MChar Mono.MString), True )
    , ( "Maybe ( String, Char )", maybeOf (pair Mono.MString Mono.MChar), False )
    , ( "a Result of the Json kernels", resultOf jsonError (own "W"), True )
    , ( "Result String Int", resultOf Mono.MString Mono.MInt, False )
    , ( "Result String (List Expectation)", resultOf Mono.MString (Mono.mList (typeIn "elm-explorations/test:Test.Expectation" "Expectation" [])), True )
    , ( "Result String (List Int)", resultOf Mono.MString (Mono.mList Mono.MInt), False )
    , ( "a type that is no custom type", Mono.MString, False )
    ]


{-| Four custom types and a `Maybe`. `Json.Decode.Error` is fixed, and `Inner` is a type in one of
its fields, which are not its real ones. `Free` is not fixed and has `Other` in a field.
-}
shapes : Mono.LayoutMap (List Mono.CtorShape)
shapes =
    let
        ctor name fields =
            { name = name, tag = 0, fieldTypes = fields }
    in
    [ ( jsonError, [ ctor "Failure" [ own "Inner", maybeOf Mono.MString ] ] )
    , ( own "Inner", [ ctor "Inner" [ Mono.MInt ] ] )
    , ( own "Free", [ ctor "Free" [ own "Other" ] ] )
    , ( own "Other", [ ctor "Other" [ Mono.MInt ] ] )
    , ( maybeOf Mono.MString, [ ctor "Just" [ Mono.MString ], { name = "Nothing", tag = 1, fieldTypes = [] } ] )
    ]
        |> List.foldl (\( t, s ) acc -> Mono.layoutMapInsert t s acc) Mono.layoutMapEmpty


{-| Builds a call of the kernel `Elm.Kernel.<home>.<name>` with a `String`.
-}
kernelCall : String -> String -> Mono.MonoType -> Mono.MonoExpr
kernelCall home name result =
    Mono.MonoCall A.zero
        (Mono.MonoVarKernel A.zero "Elm" home name (Mono.mFunction Mono.topSynth [ Mono.MString ] result))
        [ Mono.MonoVarLocal "s" Mono.MString ]
        result
        Mono.defaultCallInfo


unknownIn : Mono.MonoExpr -> List String
unknownIn expr =
    KernelVisible.unknownNative (Mono.MonoDefine expr (Mono.typeOf expr))


{-| The tests of the module docstring.
-}
suite : Test
suite =
    describe "Compiler.MonoOpt.KernelVisible"
        [ describe "isFixed"
            (List.map (\( what, t, expected ) -> test what (\_ -> KernelVisible.isFixed t |> Expect.equal expected)) answers)
        , test "each type of the tables is fixed" <|
            \_ ->
                (Set.toList Visibility.kernelOwned ++ Visibility.fixedTypes)
                    |> List.filter (\( home, name ) -> not (KernelVisible.isFixed (typeIn home name [])))
                    |> Expect.equal []
        , test "the set holds the types in the fields of a fixed type, but no Maybe that is not fixed" <|
            \_ ->
                [ jsonError, own "Inner", maybeOf Mono.MString, own "Free", own "Other" ]
                    |> List.map (KernelVisible.isVisibleInstance (KernelVisible.ofShapes TypeEnv.emptyGlobal shapes))
                    |> Expect.equal [ True, True, False, False, False ]
        , test "notFixed finds the type that is in the set for a field alone" <|
            \_ -> KernelVisible.notFixed (KernelVisible.ofShapes TypeEnv.emptyGlobal shapes) |> Expect.equal [ ( "eco/example:Main", "Inner" ) ]
        , test "a listed kernel function is known" <|
            \_ -> unknownIn (kernelCall "Url" "percentDecode" (maybeOf Mono.MString)) |> Expect.equal []
        , test "a kernel function without a C++ body, which the tables excuse, is known" <|
            \_ -> unknownIn (kernelCall "Debugger" "unsafeCoerce" Mono.MString) |> Expect.equal []
        , test "a kernel function that no table lists is an error" <|
            \_ ->
                unknownIn (kernelCall "Url" "newFunction" Mono.MString)
                    |> Expect.equal [ "The kernel function Url.newFunction is unknown to this version of eco, so I cannot tell how it reads the values it is given. Please report this." ]
        , test "a listed effect manager is known" <|
            \_ -> KernelVisible.unknownNative (Mono.MonoManagerLeaf (canonical "elm/random:Random") Mono.MInt) |> Expect.equal []
        , test "an effect manager that no table lists is an error" <|
            \_ ->
                KernelVisible.unknownNative (Mono.MonoManagerLeaf (canonical "elm/random:Random.New") Mono.MInt)
                    |> Expect.equal [ "The effect manager Random.New of elm/random is unknown to this version of eco, so I cannot tell how it reads your messages. Please report this." ]
        ]
