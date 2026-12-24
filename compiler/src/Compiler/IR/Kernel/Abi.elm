module Compiler.IR.Kernel.Abi exposing
    ( suffixSelectingKernels, boxedAbiKernels, alwaysPolymorphicModules, comparePair
    , coercionKernels, isCoercionKernel
    , debugArity
    , hasAnyFreeVar
    )

{-| A kernel function is not written in Elm, so it cannot be specialized to the
types of each use as an Elm function is. This module holds the facts that decide
which type variables of a kernel stay boxed at a use. They are apart from the
code that builds types from them, `Compiler.Monomorphize.KernelAbi`, so that
passes before monomorphization can read them too.

The _ABI_ of a kernel reference is here the type that monomorphization gives it.
The facts give three cases:

  - A kernel with a type variable in its canonical type (`hasAnyFreeVar`), and
    any kernel of a module in `alwaysPolymorphicModules`, has each type variable
    boxed.
  - A kernel in `suffixSelectingKernels` may have the concrete types of the use
    instead, so that a variant of it made for Int, Float or Char can be chosen.
  - Any other kernel has its own type.

Two more facts are about how many arguments a kernel takes. `debugArity` gives
that number for the `Debug` kernels, and `coercionKernels` lists the kernels
that need no call when they are given only their first argument.


# Kernel Tables

@docs suffixSelectingKernels, boxedAbiKernels, alwaysPolymorphicModules, comparePair


# Coercion Kernels

@docs coercionKernels, isCoercionKernel


# Kernel Arity

@docs debugArity


# Type Variables

@docs hasAnyFreeVar

-}

import Compiler.Core.TypeIds exposing (MVarId)
import Compiler.IR.Canonical as Can
import Data.Set as EverySet exposing (EverySet)
import Dict
import Maybe.Extra as Maybe



-- ============================================================================
-- CONSTANTS
-- ============================================================================


{-| The kernels, as `( home, name )` pairs, whose references may keep the
concrete types of their use where the type variables would otherwise be boxed.
The monomorphization engines set the exact condition.

Each has variants for two or three of Int, Float and Char, whose symbols end in
`_Int`, `_Float` or `_Char`. `Compiler.GenerateMlir.KernelAbi` chooses the
symbol, and uses the one without a suffix where no variant matches, as for
`Utils.compare` at `String`. Kernels that are not listed can have variants
too: for some, such as `Crash.crash`, that module chooses one from the types of
the call.

`List.map2` to `map5` have variants by the element type of the list they build.
A saturated call takes that type from its own result. They are listed so that a
reference that is not a saturated call, such as the body of
`map2 = Elm.Kernel.List.map2`, can keep it too.

-}
suffixSelectingKernels : EverySet (List String) ( String, String )
suffixSelectingKernels =
    EverySet.fromList comparePair
        [ ( "List", "cons" )
        , ( "List", "map2" )
        , ( "List", "map3" )
        , ( "List", "map4" )
        , ( "List", "map5" )
        , ( "Utils", "compare" )
        , ( "Utils", "equal" )
        , ( "Utils", "notEqual" )
        , ( "Utils", "lt" )
        , ( "Utils", "le" )
        , ( "Utils", "gt" )
        , ( "Utils", "ge" )
        , ( "Json", "wrap" )
        , ( "JsArray", "singleton" )
        , ( "JsArray", "push" )
        , ( "JsArray", "unsafeSet" )
        , ( "MVar", "put" )
        , ( "Scheduler", "succeed" )
        , ( "Scheduler", "fail" )
        , ( "Json", "succeed" )
        , ( "Json", "decodeNull" )
        , ( "Basics", "add" )
        , ( "Basics", "sub" )
        , ( "Basics", "mul" )
        , ( "Basics", "pow" )
        , ( "String", "fromNumber" )
        ]


{-| The suffix-selecting kernels whose variants take and return boxed values, as
the kernel without a suffix does. Their variants differ in the element type of
the list they build, not in how arguments are passed.

Where the type variables of a reference to one would otherwise be boxed, it
keeps the concrete types of its use only if
`Compiler.Monomorphize.KernelAbi.sameTopLevelAbi` holds between the two types.

-}
boxedAbiKernels : EverySet (List String) ( String, String )
boxedAbiKernels =
    EverySet.fromList comparePair
        [ ( "List", "map2" )
        , ( "List", "map3" )
        , ( "List", "map4" )
        , ( "List", "map5" )
        ]


{-| The _coercion kernels_, as `( home, name )` pairs: kernels of two arguments
whose first argument is a function under another type, and which apply it to the
second. Given the first argument alone, such a kernel stands for that function.
`HtmlAsJson.taggerFunction : Tagger -> (a -> msg)` is one, since natively and on
the JVM a `Tagger` is the Elm function itself.

A call with exactly one argument is therefore compiled to the argument, and only
its Elm type changes. `Compiler.PreMono.TypedKernelValues` leaves such a call as
it is, where it can make a lambda of another kernel's: the lambda would take
its parameter at the type `a` has in the call, which the signature leaves
unconnected to the function's own. With two arguments, it is an ordinary kernel
call.

A kernel belongs here only if its first argument is the function itself in both
the C++ and the Java kernel. The JavaScript back end does not read this table.

-}
coercionKernels : EverySet (List String) ( String, String )
coercionKernels =
    EverySet.fromList comparePair
        [ ( "HtmlAsJson", "taggerFunction" )
        ]


{-| Returns whether the kernel `home.name` is a coercion kernel
(`coercionKernels`).
-}
isCoercionKernel : String -> String -> Bool
isCoercionKernel home name =
    EverySet.member comparePair ( home, name ) coercionKernels


{-| The modules whose kernels get the mode
`Compiler.Monomorphize.KernelAbi.PreserveVars` even when the type at hand has no
type variable.
-}
alwaysPolymorphicModules : EverySet (List String) String
alwaysPolymorphicModules =
    EverySet.fromList List.singleton [ "Debug" ]


{-| Returns the declared arity of the `Debug` kernel `name`: 2 for `log`, 1 for
`toString` and `todo`, and `Nothing` for any other name. These are fixed by
Elm's `Debug` API, the only functions a `VarDebug` can name. A kernel's
declared arity is the number of arguments it takes (MONO_037), which is fewer
than its type's arrows when a use makes its result variable a function
(`Debug.log "fn" String.reverse` is a function).
-}
debugArity : String -> Maybe Int
debugArity name =
    case name of
        "log" ->
            Just 2

        "toString" ->
            Just 1

        "todo" ->
            Just 1

        _ ->
            Nothing


{-| Returns the key under which a `( home, name )` pair is stored in an
`EverySet`, the two strings as a list.
-}
comparePair : ( String, String ) -> List String
comparePair ( a, b ) =
    [ a, b ]



-- ============================================================================
-- FREE TYPE VARIABLES
-- ============================================================================


{-| Returns whether `canType` has any type variable, stopping at the first one
found. It counts exactly what
`Compiler.Monomorphize.KernelAbi.freeVarIds` collects, including a record's
extension variable and both the body and the arguments of a holey alias, so
`hasAnyFreeVar t == not (List.isEmpty (freeVarIds t []))`.
-}
hasAnyFreeVar : Can.Type MVarId -> Bool
hasAnyFreeVar canType =
    case canType of
        Can.TVar _ ->
            True

        Can.TLambda _ from to ->
            hasAnyFreeVar from || hasAnyFreeVar to

        Can.TType _ _ args ->
            List.any hasAnyFreeVar args

        Can.TRecord fields maybeExt ->
            case maybeExt of
                Just _ ->
                    True

                Nothing ->
                    List.any (\( _, Can.FieldType _ t ) -> hasAnyFreeVar t) (Dict.toList fields)

        Can.TTuple a b rest ->
            List.any hasAnyFreeVar (a :: b :: Maybe.toList rest)

        Can.TUnit ->
            False

        Can.TAlias _ _ _ (Can.Filled inner) ->
            hasAnyFreeVar inner

        Can.TAlias _ _ args (Can.Holey inner) ->
            hasAnyFreeVar inner || List.any (\( _, t ) -> hasAnyFreeVar t) args
