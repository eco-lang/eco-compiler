module Compiler.IR.Kernel.Abi exposing
    ( suffixSelectingKernels, boxedAbiKernels, alwaysPolymorphicModules, comparePair
    , coercionKernels, isCoercionKernel
    , debugArity
    , hasAnyFreeVar
    )

{-| What decides which kernel references keep a boxed ABI, independent of how
the ABI type is built. A kernel whose canonical type has no type variable has
one signature; a kernel with a type variable, or any kernel of a module in
`alwaysPolymorphicModules`, has one boxed root implementation. The kernels in
`suffixSelectingKernels` are the exception: a caller may keep the concrete
call-site type, so that a C++ variant can be picked.

`Compiler.Monomorphize.KernelAbi` builds the ABI types from these facts; the
passes before monomorphization use them to decide which kernel references can
be forwarded.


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


{-| The kernels, as `( home, name )` pairs, for which a call site may keep its
concrete call-site type instead of the boxed ABI that
`canTypeToMonoType_preserveVars` builds. The exact condition is the callers'. A kernel outside
this set never reaches its `_Int`, `_Float` or `_Char` variant, because by the
time the symbol is chosen the element type is already `CEcoValue`.

Two kinds of kernel are listed. Element-aware container kernels (`List.cons`,
`List.map2` to `map5`, `Json.wrap`, the `JsArray` element kernels, `MVar.put`)
use the concrete element type. `List.mapN` is listed so that a reference that
is not a saturated call (the alias body `map2 = Elm.Kernel.List.map2`, which a
`List.map2` passed as a value reaches) keeps its result element too: the
kernel builds the list in that element's kind, which no callback closure can
supply when its own result is boxed, as a polymorphic-result kernel's is. Primitive-specialized kernels (the `Utils` comparisons, `Basics.add`,
`sub`, `mul` and `pow`, `String.fromNumber`) have per-type C++ variants.
`Scheduler.succeed` and `fail` have variants that build a Task holding an Int,
Float or Char payload raw, and `Json.succeed` and `decodeNull` variants that
build a decoder holding its value raw (plans/eco-span-02-canonical-kinds.md, G3).

The symbol choice is `Compiler.GenerateMlir.KernelAbi`'s; where no variant
matches the types (e.g. `Utils.compare` at `String`) the boxed root symbol is
used.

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


{-| The suffix-selecting kernels whose variants share the boxed root's ABI:
the concrete type may only refine what lies inside an argument or result,
never make a top-level argument or the result an `Int`, `Float` or `Char`.
`List.map2` to `map5` are the members; their variants differ only in the
element kind of the list they build. A caller keeps the concrete type of such
a kernel only where its top-level ABI is the boxed one
(`Compiler.Monomorphize.KernelAbi.sameTopLevelAbi`). A raw kernel reference
in a kernel module has no signature, so its type comes from the use alone and
can make an argument an `Int`, which would give the kernel a second ABI.
-}
boxedAbiKernels : EverySet (List String) ( String, String )
boxedAbiKernels =
    EverySet.fromList comparePair
        [ ( "List", "map2" )
        , ( "List", "map3" )
        , ( "List", "map4" )
        , ( "List", "map5" )
        ]


{-| The _coercion kernels_, as `( home, name )` pairs (MONO\_037's exception,
plans/eco-0.3.0-elm-exp-issue-fixes.md F5): a kernel of declared arity 2 whose
first argument already is the Elm closure it stands for, so that the kernel
applied to that one argument is that closure, and applied to two it is the
closure applied to the second. `HtmlAsJson.taggerFunction tagger` is the tagger
of an `Html.map` (a `Tagger`, which is the Elm function itself on every backend:
JS returns `tagger.a`, the function).

Such a kernel applied to exactly one argument is not eta-expanded by
`Compiler.PreMono.TypedKernelValues`, and code generation lowers the call to the
argument's value (`Compiler.GenerateMlir.Expr.generateCoercionKernelCall`): in
SSA the value is unchanged (a closure is always `!eco.value`), only its Elm type
changes, from `Tagger` to `a -> msg`. Whoever applies the closure then applies
the real one, whose parameter kinds are its own: the Json kernel's callback
application passes the message in its own kind, so a message type that the
kernel's signature makes up (`a`) is never consulted there. A saturated call,
or the kernel used as a value, is an ordinary kernel call.

A kernel belongs here only if its first argument is the closure on every backend
(native, JVM and JS) and the call with one argument has no effect.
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


{-| The modules whose kernels always get `PreserveVars`, even when the kernel's
type has no type variable. The one member is `Debug`.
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
