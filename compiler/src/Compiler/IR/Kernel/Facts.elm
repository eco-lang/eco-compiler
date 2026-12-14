module Compiler.IR.Kernel.Facts exposing
    ( KernelFacts, CallTimeEffect(..), GcAlloc(..), Totality(..), ParamMode(..)
    , DevirtPolicy(..), ShapeGuard(..), devirtOf
    , HofAxis(..)
    , lookup, lookupSymbol, rows
    , gcLeafEligible, droppable
    , CostClass(..), costClass
    , droppableFor, hoistableFor
    )

{-| A kernel is a function implemented in C++ in the runtime rather than in Elm,
and the compiler cannot see its body. Several optimisations want to delete,
merge, price or call a kernel directly, and each needs to know something about
what that body does. This module is the one table of those facts, each read by
hand from the C++ source, so that every optimisation gets the same answer.

**The key.** A row is keyed by a _Mono key_: the `( prefix, home, name )` of a
kernel reference after monomorphization, such as `( "Elm", "Utils", "equal" )`.
The prefix, `Elm` or `Eco`, is part of the key, because the two kernels share
some homes (`File`, `Http`, `Process`) and a row records one kernel's C++. The
key does not carry the `_Int`, `_Float` or `_Char` suffix that names a typed
variant of the emitted C symbol. `lookup` takes a Mono key.
`splitSymbol` turns an emitted symbol into one, and `lookupSymbol` looks a
symbol's row up through it.

**Whitelist discipline.** A kernel with no row licenses nothing: whoever asks
must behave as it would if this table did not exist. `lookup` answers `Nothing`
for such a kernel, the key forms of the derived facts answer `False`, and
`devirtOf` answers `DevirtNo`. A `Nothing` is never a default to be filled
with a guess.

**A row.** Most stored fields of `KernelFacts` answer one question about the
C++ body, and each axis has a value that means "do not know":
`EffObservableIO`, `GcUnbounded`, `cppAlloc = True`, `HofUnknown`,
`MayDiverge`, `cseSafe = False`, and `params = []` for the borrow axis.

Rows are built from one of two private bases. An _audited_ row starts from a
body that has been read for effects and found pure. An _unaudited_ row starts
from every axis at "do not know"; no such row in the table changes `cseSafe` or
`gcAlloc`, so none licenses deleting, merging or gc-leaf marking a call. It is
there to carry what is known, such as the borrow axis, a higher-order flag, an
effect, a divergence note or a devirtualization registration.

**Derived facts.** What the consumers ask is computed from the stored fields,
never stored: `canTriggerGC`, `gcLeafEligible`, `droppable`, `hoistable`,
`mayCallBackIntoElm` and `costClass`. Two of them, `droppable` and
`hoistable`, also come in a form that takes a key instead of a row (the name
ending in `For`), which folds in the whitelist default.

**Checking.** The rules a row must obey, such as "`cseSafe` needs no effect,
no call-back and a totality other than `MayDiverge`", are checked by the
_table check_, `validationErrors` of the test module
`Compiler.IR.Kernel.FactsValidation`, which is empty exactly when every row
passes and no key is repeated. The compiler never evaluates it, so the table
is only as consistent as the test that asserts that list is empty.

Some kernels are deliberately not listed. `File.fileExists`, `File.dirExists`,
`Env.lookup` and `Scheduler.spawn` each return a task that holds on to its
argument. They have no row, rather than a row that marks the argument owned.

@docs KernelFacts, CallTimeEffect, GcAlloc, Totality, ParamMode
@docs DevirtPolicy, ShapeGuard, devirtOf
@docs HofAxis
@docs lookup, lookupSymbol, rows
@docs gcLeafEligible, droppable
@docs CostClass, costClass
@docs droppableFor, hoistableFor

-}

import Compiler.Core.Name exposing (Name)
import Dict exposing (Dict)


{-| What a call to the kernel does that can be observed, at the moment it is
called.

`EffNone` means nothing observable happens. The kernels in the table that build
a task are `EffNone`: the work the task describes happens when the scheduler
runs it, not when the kernel returns it.

`EffObservableIO` covers input and output of any kind. It is also the "do not
know" value, so the unaudited base has it.

`EffRuntimeState` is a change to state held inside the runtime itself.

`EffNoreturn` means the call ends the process instead of returning.
the table check rejects it on a row whose totality is `Total`.

-}
type CallTimeEffect
    = EffNone
    | EffObservableIO
    | EffNoreturn


{-| How much a call allocates on the Eco heap, the heap the garbage collector
manages. Memory the C++ code takes for itself is recorded separately, by the
`cppAlloc` field of `KernelFacts`.

`GcNone` means no allocation on any path through the call.

`GcFixed n` means at most `n` objects per call, each of a size known in
advance. the table check requires `n` to be positive; zero is written
`GcNone`.

`GcUnbounded` means the number or size of the objects depends on the
arguments. It is also the "do not know" value.

-}
type GcAlloc
    = GcNone
    | GcFixed Int
    | GcUnbounded


{-| Whether a call always returns normally.

`Total` calls always return. A `Throws` call can fail instead of returning,
and the table check requires its row to carry a divergence note.
`MayDiverge` is for a call that may never return, and is also the "do not know"
value.

-}
type Totality
    = Total
    | Throws
    | MayDiverge


{-| Whether the kernel applies an Elm function value passed to it, and so runs
Elm code before it returns. This is the _HOF axis_, for higher-order function.
It is answered from the C++ body, not from the kernel's Elm type: a kernel that
takes a function and stores it without applying it, as `Scheduler.andThen`
does, is `HofNo`.

`HofNo` and `HofYes` are audited answers. `HofUnknown` means nobody has looked.

The two kinds of question read `HofUnknown` differently. A question about
safety reads it as "may call back", through `mayCallBackIntoElm`: it makes
`canTriggerGC` true, and the table check rejects a row that has it and is
`cseSafe`. A question about cost reads it as not knowing: `costClass` answers
`CUnknown`, not `CHof`, so a row that has not been audited on this axis asserts
no price. Only `HofYes` gives `CHof`, which is why every higher-order row states
it.

-}
type HofAxis
    = HofUnknown
    | HofNo
    | HofYes


{-| Returns whether the kernel may run Elm code during the call: true unless its
HOF axis is audited as `HofNo`.
-}
mayCallBackIntoElm : KernelFacts -> Bool
mayCallBackIntoElm f =
    f.callsBack /= HofNo


{-| How a kernel treats one of its arguments, for the borrow analysis.

`PBorrowed` means the call does not take ownership of the argument. Whether
the result may be or contain the argument is recorded separately, in
`resultAliases`.

`POwned` means it may store the argument, return it, or pass it to code it does
not know.

-}
type ParamMode
    = PBorrowed
    | POwned


{-| Whether a call site may call the kernel directly instead of through a
function value, which is what _devirtualization_ means here.

`DevirtNo` means the kernel is not registered, and a call keeps its indirect
form. This is the answer for every row that does not say otherwise, and
`devirtOf` gives it for an unlisted kernel.

`DevirtAt arity guard` registers the kernel. `arity` is the number of arguments
a call in Elm passes, which a site's argument count is compared against. It is
not the number of parameters of the C++ export, which can differ: an export may
take an operand the compiler adds, as `Debug.toString` takes a type id, or a
kernel with no parameters may be applied to `()`. `guard` restricts the types a
site may have, as `ShapeGuard` describes. the table check requires `arity` to
be non-negative and equal to the length of `params` when `params` is not
empty, the row to carry evidence, and every guard position to be `-1` or an
argument index from 0 to `arity - 1`.

Registering a kernel matters beyond removing the indirection. A direct call
names the kernel, so anything that reads this row's `cseSafe` and `totality` to
merge or delete calls can now act at that site. Those fields should therefore
be audited before a kernel is registered. A row left on the unaudited base is
safe to register, since its `cseSafe` is `False`, but it gains only the direct
call.

-}
type DevirtPolicy
    = DevirtNo
    | DevirtAt Int ShapeGuard


{-| A condition on the types at a call site, which must hold before the site
calls a registered kernel directly. The emitted symbol and the declared
argument and result types of a direct kernel call follow from the types at the
site, and an `Int`, `Float` or `Char` there is passed as an unboxed scalar, a
raw machine value rather than a pointer. An unresolved `number` type variable
counts as one too, since it can be fixed to `Int` before code is emitted.

`ShapeAny` accepts every site. It suits a kernel with typed variants for the
unboxed cases, such as `Basics.add`, or one whose only export takes and returns
unboxed scalars, such as `Basics.round`.

`ShapeNoUnboxedScalarAt positions` declines a site where any listed position
is an unboxed scalar. A position is a 0-based argument index, or `-1` for the
result. It is for positions where the kernel has only a boxed export: a site
that derived a scalar there would declare the kernel with a signature that
conflicts with its real one. For `List.cons`, an `Int` tail would read the
tail list's pointer as an integer. A declined site keeps its indirect call.

-}
type ShapeGuard
    = ShapeAny
    | ShapeNoUnboxedScalarAt (List Int)


{-| One row of the table: what the C++ body of one kernel was found to do.

`params` holds the borrow mode of each argument, and an empty list means the
borrow axis has not been audited, not that the kernel takes no arguments.
`cppAlloc` records memory the C++ code takes for itself, which does not stop a
call being a gc-leaf but does keep it out of `CGcLeaf` in `costClass`.

-}
type alias KernelFacts =
    { params : List ParamMode
    , resultAliases : List Int -- indexes into params of arguments the result may be or contain
    , callTimeEffect : CallTimeEffect
    , gcAlloc : GcAlloc
    , cppAlloc : Bool
    , callsBack : HofAxis
    , cseSafe : Bool -- no effect, no call-back, and the result depends only on the arguments
    , totality : Totality
    , divergence : Maybe String -- how the C++ departs from the Elm meaning or the inline version
    , devirt : DevirtPolicy
    , evidence : String -- where in the C++ source the row was read from; needs a .cpp: or .hpp: anchor
    }


{-| The base of every unaudited row: each axis at its "do not know" value,
`params` empty, no evidence, and no devirtualization registration. A row built
from it answers `False` for `gcLeafEligible`, `droppable` and `hoistable`, and
`True` for `canTriggerGC`, unless it overrides the fields those read. With
`evidence` still empty it fails the table check.
-}
unaudited : KernelFacts
unaudited =
    { params = []
    , resultAliases = []
    , callTimeEffect = EffObservableIO
    , gcAlloc = GcUnbounded
    , cppAlloc = True
    , callsBack = HofUnknown
    , cseSafe = False
    , totality = MayDiverge
    , divergence = Nothing
    , devirt = DevirtNo
    , evidence = ""
    }


{-| The base of every audited row, for a kernel whose C++ body was read and found
to have no call-time effect, no call back into Elm, and no path that fails to
return. It is `cseSafe`. It has `cppAlloc = False` and still `GcUnbounded`; a
row sets either allocation field as its kernel's body requires.
-}
auditedPure : KernelFacts
auditedPure =
    { unaudited
        | callTimeEffect = EffNone
        , cppAlloc = False
        , callsBack = HofNo
        , cseSafe = True
        , totality = Total
    }



-- DERIVED FACTS


{-| Returns whether a garbage collection can happen during a call: true if the
kernel may allocate on the Eco heap, or may run Elm code, which can allocate.
`cppAlloc` does not count.
-}
canTriggerGC : KernelFacts -> Bool
canTriggerGC f =
    f.gcAlloc /= GcNone || mayCallBackIntoElm f


{-| Returns whether a call is a _gc-leaf_: one during which no garbage
collection can happen, because it neither allocates on the Eco heap nor runs
Elm code.
-}
gcLeafEligible : KernelFacts -> Bool
gcLeafEligible f =
    not (canTriggerGC f)


{-| Returns whether the row licenses deleting a call whose result is unused:
it is `cseSafe` and `Total`.
-}
droppable : KernelFacts -> Bool
droppable f =
    f.cseSafe && f.totality == Total


{-| Returns whether the row licenses merging two calls with the same arguments
into one. This is `cseSafe` alone, so it can hold for a `Throws` row, where
`droppable` cannot. It says nothing about allocation: a merged call that
allocates leaves one value where there would have been two.
-}
hoistable : KernelFacts -> Bool
hoistable f =
    f.cseSafe


{-| A rough price for a kernel call, for an inliner's cost model, derived from
the row by `costClass`. It says only what the audit knows, whether the call
allocates and whether it runs Elm code.

`CGcLeaf` is a call that allocates nothing, on the Eco heap or in C++, and
never runs Elm code.

`CAlloc` is a call that may allocate, on either heap, and never runs Elm code.

`CHof` is a call audited as applying an Elm function value.

`CUnknown` is a call whose HOF axis has not been audited, which says nothing
about its price.

-}
type CostClass
    = CGcLeaf
    | CAlloc
    | CHof
    | CUnknown


{-| Returns the cost class of a call. The HOF axis decides first: `HofUnknown`
gives `CUnknown` and `HofYes` gives `CHof`. Only for `HofNo` does allocation
matter, giving `CAlloc` when `gcAlloc` is not `GcNone` or `cppAlloc` is set,
and `CGcLeaf` otherwise.

So `CGcLeaf` is narrower than `gcLeafEligible`: a gc-leaf call that uses C++
memory, such as `Utils.equal`, is `CAlloc`.

-}
costClass : KernelFacts -> CostClass
costClass f =
    case f.callsBack of
        HofUnknown ->
            CUnknown

        HofYes ->
            CHof

        HofNo ->
            if f.gcAlloc /= GcNone || f.cppAlloc then
                CAlloc

            else
                CGcLeaf



-- KEY FORMS
--
-- The same facts asked of a Mono key, with the whitelist default folded in: an
-- unlisted key answers False, so no caller has to choose the default itself.


{-| Returns `droppable` of the key's row, or `False` for an unlisted key.
-}
droppableFor : ( Name, Name, Name ) -> Bool
droppableFor key =
    lookup key |> Maybe.map droppable |> Maybe.withDefault False


{-| Returns `hoistable` of the key's row, or `False` for an unlisted key.
-}
hoistableFor : ( Name, Name, Name ) -> Bool
hoistableFor key =
    lookup key |> Maybe.map hoistable |> Maybe.withDefault False



-- LOOKUP


{-| Looks up the row for a Mono key, `( prefix, home, name )` with no ABI
suffix. `Nothing` means the kernel is unlisted and licenses nothing.
-}
lookup : ( Name, Name, Name ) -> Maybe KernelFacts
lookup key =
    Dict.get key table


{-| Looks up the row for an emitted C symbol, such as
`Elm_Kernel_Utils_compare_Float`, by turning it into a Mono key with
`splitSymbol`. Anything that is not a kernel symbol, or names an unlisted
kernel, gives `Nothing`.

A typed variant shares its base kernel's row.

-}
lookupSymbol : String -> Maybe KernelFacts
lookupSymbol sym =
    splitSymbol sym |> Maybe.andThen lookup


{-| Turns an emitted kernel symbol into a Mono key:
`Elm_Kernel_Utils_compare_Float` gives `Just ( "Elm", "Utils", "compare" )`.

It takes the prefix from the leading `Elm_Kernel_` or `Eco_Kernel_`, the text
up to the next `_` as the home and the rest as the name, and removes any `_Int`,
`_Float`, `_Char` or `_typed` ending from the name (`_typed` is the type-id variant
of a Dynamic kernel, plans/dynamic.md). A symbol without either prefix
(`eco_gc_alloc_region_fast`, `Eco_Runtime_getOrderLT`), or with no `_` after
it, gives `Nothing`. A home containing `_` would be split in the wrong place.

-}
splitSymbol : String -> Maybe ( Name, Name, Name )
splitSymbol sym =
    let
        afterPrefix : Maybe ( Name, String )
        afterPrefix =
            -- Both prefixes are 11 characters long.
            if String.startsWith "Elm_Kernel_" sym || String.startsWith "Eco_Kernel_" sym then
                Just ( String.left 3 sym, String.dropLeft 11 sym )

            else
                Nothing

        dropAbiSuffix : String -> String
        dropAbiSuffix s =
            List.foldl
                (\suf acc ->
                    if String.endsWith suf acc then
                        String.dropRight (String.length suf) acc

                    else
                        acc
                )
                s
                [ "_Int", "_Float", "_Char", "_typed" ]
    in
    afterPrefix
        |> Maybe.andThen
            (\( prefix, rest ) ->
                case String.indexes "_" rest of
                    i :: _ ->
                        Just ( prefix, String.left i rest, dropAbiSuffix (String.dropLeft (i + 1) rest) )

                    [] ->
                        Nothing
            )


{-| The rows indexed by Mono key, for `lookup`. If two rows had the same key the
later would win here; the table check reports that.
-}
table : Dict ( Name, Name, Name ) KernelFacts
table =
    Dict.fromList rows



-- THE TABLE


{-| Returns the devirtualization registration for a Mono key. An unlisted kernel
is not registered: it gives `DevirtNo`.
-}
devirtOf : ( Name, Name, Name ) -> DevirtPolicy
devirtOf key =
    lookup key
        |> Maybe.map .devirt
        |> Maybe.withDefault DevirtNo


{-| Every row of the table, in the order written, unaudited rows included.

The rows fall into groups. The audited rows come first, ending with the
kernels that build tasks. The unaudited rows follow: most of the higher-order
kernels, which state `HofYes`; rows that carry the borrow axis, some with a
devirtualization registration or an effect as well; and rows that exist to
record a divergence note.

-}
rows : List ( ( Name, Name, Name ), KernelFacts )
rows =
    -- Audited pure rows that allocate nothing on the Eco heap.
    [ ( ( "Elm", "Utils", "equal" )
      , { auditedPure
            | params = [ PBorrowed, PBorrowed ]
            , gcAlloc = GcNone
            , cppAlloc = True -- dictEq uses std::vector working stacks
            , divergence = Just "functions compare unequal unless the same closure (elm/core crashes; design_docs/elm-divergence.md 4.1); pairs past depth 100 are deferred and still compared, as in elm/core (UTILS-05)"

            -- `(==)` takes two arguments. Typed variants serve unboxed
            -- arguments, and every variant returns a boxed value, so only the
            -- result is guarded.
            , devirt = DevirtAt 2 (ShapeNoUnboxedScalarAt [ -1 ])
            , evidence = "elm-kernel-cpp/src/core/UtilsExports.cpp:107-109 (equalRespectingConstants :94-105); elm-kernel-cpp/src/core/Utils.cpp:470-472 (eqHelp :521-734, dictEq :747-797); runtime/src/allocator/StringOps.hpp:1486-1533; runtime/src/allocator/HeapHelpers.hpp:822"
        }
      )
    , ( ( "Eco", "Bitmap", "index" )
        -- Two raw Ints in, a raw Int out: no heap value read or built.
      , { auditedPure
            | params = [ PBorrowed, PBorrowed ]
            , gcAlloc = GcNone
            , evidence = "system-kernel-cpp/src/eco-system/Bitmap/BitmapExports.cpp:15-18"
        }
      )
    , ( ( "Eco", "Bitmap", "popCount32" )
      , { auditedPure
            | params = [ PBorrowed ]
            , gcAlloc = GcNone
            , evidence = "system-kernel-cpp/src/eco-system/Bitmap/BitmapExports.cpp:20-22"
        }
      )
    , ( ( "Eco", "FNV", "hash" )
        -- The value hash (design_docs/theory/runtime/value-hash.md, definition
        -- v5): a bounded read-only walk (depth 16, 256 items, every String unit
        -- and Bytes byte once) that allocates nothing and never runs Elm code.
        -- Only the ECO_HASH_CENSUS=1 diagnostic path uses a std::vector;
        -- cppAlloc describes normal runs.
      , { auditedPure
            | params = [ PBorrowed ]
            , gcAlloc = GcNone
            , evidence = "system-kernel-cpp/src/eco-system/FNV/FNVExports.cpp:25-27; runtime/src/allocator/ValueHash.cpp (eco_hash_value, Hasher)"
        }
      )
    , ( ( "Eco", "Hash", "stringWithSeed" )
        -- A raw Int seed and a borrowed String in, a raw Int out: the String is
        -- read in place (its UTF-8 bytes, or one code unit at a time through
        -- StringOps::charAt, which does not allocate), plans/native-perf-gaps-from-jvm-study.md P2.2.
      , { auditedPure
            | params = [ PBorrowed, PBorrowed ]
            , gcAlloc = GcNone
            , evidence = "eco-kernel-cpp/src/eco-kernel/HashExports.cpp:10-12; eco-kernel-cpp/src/eco-kernel/Hash.cpp:28-52 (stringWithSeed); eco-kernel-cpp/src/eco-kernel/ExportHelpers.hpp:47-59 (toPtr, resolveFast)"
        }
      )
    , ( ( "Eco", "Hash", "string64" )
        -- As stringWithSeed, with the 64-bit FNV-1a step.
      , { auditedPure
            | params = [ PBorrowed, PBorrowed ]
            , gcAlloc = GcNone
            , evidence = "eco-kernel-cpp/src/eco-kernel/HashExports.cpp:14-16; eco-kernel-cpp/src/eco-kernel/Hash.cpp:54-83 (string64); eco-kernel-cpp/src/eco-kernel/ExportHelpers.hpp:47-59 (toPtr, resolveFast)"
        }
      )
    , ( ( "Eco", "FNV", "hashed" )
        -- Hash.hashed (HEAP_089): hashes the argument (as FNV.hash) and stores
        -- it in one new Tag_Hashed object, so it is owned.
      , { auditedPure
            | params = [ POwned ]
            , gcAlloc = GcFixed 1
            , cppAlloc = True
            , evidence = "system-kernel-cpp/src/eco-system/FNV/FNVExports.cpp:29-42 (eco_hash_value, then one eco_alloc_with_roots of Tag_Hashed with the value rooted)"
        }
      )
    , ( ( "Eco", "FNV", "value" )
        -- Hash.value: the Hashed's value field. Called at a known type it is the
        -- eco.hashed.value op instead (GenerateMlir.Expr, F4); this row covers
        -- the kernel as a function value.
      , { auditedPure
            | params = [ PBorrowed ]
            , resultAliases = [ 0 ]
            , gcAlloc = GcNone
            , evidence = "system-kernel-cpp/src/eco-system/FNV/FNVExports.cpp:44-48"
        }
      )
    , ( ( "Eco", "Dynamic", "isSupported" )
        -- Dynamic.isSupported: the True constant (plans/dynamic.md).
      , { auditedPure
            | params = []
            , gcAlloc = GcNone
            , evidence = "experimental-kernel-cpp/src/eco-experimental/Dynamic/DynamicExports.cpp:312-314 (returns the True constant)"
        }
      )
    , ( ( "Eco", "Dynamic", "from" )
        -- Dynamic.from: one new Dynamic holding the argument, so it is owned. Called as
        -- Eco_Kernel_Dynamic_from_typed with the type id (Facts.splitSymbol strips _typed).
      , { auditedPure
            | params = [ POwned ]
            , gcAlloc = GcFixed 1
            , evidence = "experimental-kernel-cpp/src/eco-experimental/Dynamic/DynamicExports.cpp:317-319 (from_typed: one makeDynamic, runtime/src/allocator/DynamicHeap.hpp:40-50, the value rooted and stored)"
        }
      )
    , ( ( "Eco", "Dynamic", "witnessFor" )
        -- Dynamic.witness: one new Witness. Called as Eco_Kernel_Dynamic_witnessFor_typed; two
        -- calls merge only with equal CallInfo.printType, so only at the same type.
      , { auditedPure
            | params = [ PBorrowed ]
            , gcAlloc = GcFixed 1
            , evidence = "experimental-kernel-cpp/src/eco-experimental/Dynamic/DynamicExports.cpp:331-336 (witnessFor_typed: one custom1 Witness)"
        }
      )
    , ( ( "Eco", "Dynamic", "typeIdOf" )
        -- The Dynamic's type id.
      , { auditedPure
            | params = [ PBorrowed ]
            , gcAlloc = GcNone
            , evidence = "experimental-kernel-cpp/src/eco-experimental/Dynamic/DynamicExports.cpp:348-350 (reads slot 0)"
        }
      )
    , ( ( "Eco", "Dynamic", "unsafeValue" )
        -- The Dynamic's payload, which the result is.
      , { auditedPure
            | params = [ PBorrowed ]
            , resultAliases = [ 0 ]
            , gcAlloc = GcNone
            , evidence = "experimental-kernel-cpp/src/eco-experimental/Dynamic/DynamicExports.cpp:353-355 (returns slot 1 as it is)"
        }
      )
    , ( ( "Eco", "Dynamic", "children" )
        -- A Dynamic per child, and the list of them.
      , { auditedPure
            | params = [ PBorrowed ]
            , gcAlloc = GcUnbounded
            , cppAlloc = True
            , evidence = "experimental-kernel-cpp/src/eco-experimental/Dynamic/DynamicExports.cpp:358-367 (collects the children in a RootedElems, then one Dynamic each and a list)"
        }
      )
    , ( ( "Eco", "Dynamic", "childAt" )
        -- One child as a new Dynamic, or the argument.
      , { auditedPure
            | params = [ PBorrowed, PBorrowed ]
            , resultAliases = [ 1 ]
            , gcAlloc = GcUnbounded
            , cppAlloc = True
            , evidence = "experimental-kernel-cpp/src/eco-experimental/Dynamic/DynamicExports.cpp:370-378 (the Dynamic itself, or a new one for the child)"
        }
      )
    , ( ( "Eco", "Dynamic", "fieldIndex" )
        -- A record field's index; reads only.
      , { auditedPure
            | params = [ PBorrowed, PBorrowed ]
            , gcAlloc = GcNone
            , cppAlloc = True
            , evidence = "experimental-kernel-cpp/src/eco-experimental/Dynamic/DynamicExports.cpp:381-392 (toStdString of the name, then a walk)"
        }
      )
    , ( ( "Eco", "Dynamic", "ctorNameOf" )
        -- A new String.
      , { auditedPure
            | params = [ PBorrowed ]
            , gcAlloc = GcUnbounded
            , cppAlloc = True
            , evidence = "experimental-kernel-cpp/src/eco-experimental/Dynamic/DynamicExports.cpp:395-401 (one String of the name)"
        }
      )
    , ( ( "Eco", "Dynamic", "toString" )
        -- Debug.toString of the payload: a new String.
      , { auditedPure
            | params = [ PBorrowed ]
            , gcAlloc = GcUnbounded
            , cppAlloc = True
            , evidence = "experimental-kernel-cpp/src/eco-experimental/Dynamic/DynamicExports.cpp:404-410 (eco_value_to_string_typed, runtime/src/allocator/RuntimeExports.cpp)"
        }
      )
    , ( ( "Eco", "JsonAuto", "fromDynamic" )
        -- Json.Auto.encode: the Value of the Dynamic's value at its type, which
        -- may be the payload itself (a Json.Value) or a view holding it, so the
        -- result aliases the argument (plans/json-value-native-representation.md).
      , { auditedPure
            | params = [ PBorrowed ]
            , resultAliases = [ 0 ]
            , gcAlloc = GcUnbounded
            , cppAlloc = True
            , evidence = "experimental-kernel-cpp/src/eco-experimental/JsonAuto/JsonAutoExports.cpp:Eco_Kernel_JsonAuto_fromDynamic (json::fromTyped, runtime/src/allocator/JsonMapping.cpp: the payload's own Value word, one scalar Custom or String, one JSON view Custom over the payload, or the sentinel object: two Strings, two ElmArrays and three Customs, its text kept in a per-thread C++ cache)"
        }
      )
    , ( ( "Eco", "JsonAuto", "decoder" )
        -- Json.Auto.decoder: one decoder node holding the type id, which elm/json's
        -- interpreter runs.
      , { auditedPure
            | params = [ PBorrowed ]
            , gcAlloc = GcFixed 1
            , evidence = "experimental-kernel-cpp/src/eco-experimental/JsonAuto/JsonAutoExports.cpp:Eco_Kernel_JsonAuto_decoder (one custom1 of ctor json::kDecAuto with the unboxed id)"
        }
      )
    , ( ( "Eco", "Dynamic", "typeKind" )
        -- A type's kind code.
      , { auditedPure
            | params = [ PBorrowed ]
            , gcAlloc = GcNone
            , evidence = "experimental-kernel-cpp/src/eco-experimental/Dynamic/DynamicExports.cpp:413-415 (reads the type graph)"
        }
      )
    , ( ( "Eco", "Dynamic", "typeName" )
        -- Dynamic type reader: a new String.
      , { auditedPure
            | params = [ PBorrowed ]
            , gcAlloc = GcUnbounded
            , cppAlloc = True
            , evidence = "experimental-kernel-cpp/src/eco-experimental/Dynamic/DynamicExports.cpp:418-424 (reads the type graph, then builds a String or a List)"
        }
      )
    , ( ( "Eco", "Dynamic", "typeArgs" )
        -- Dynamic type reader: a new List.
      , { auditedPure
            | params = [ PBorrowed ]
            , gcAlloc = GcUnbounded
            , cppAlloc = True
            , evidence = "experimental-kernel-cpp/src/eco-experimental/Dynamic/DynamicExports.cpp:427-429 (reads the type graph, then builds a String or a List)"
        }
      )
    , ( ( "Eco", "Dynamic", "fieldNames" )
        -- Dynamic type reader: a new List.
      , { auditedPure
            | params = [ PBorrowed ]
            , gcAlloc = GcUnbounded
            , cppAlloc = True
            , evidence = "experimental-kernel-cpp/src/eco-experimental/Dynamic/DynamicExports.cpp:432-445 (reads the type graph, then builds a String or a List)"
        }
      )
    , ( ( "Eco", "Dynamic", "fieldTypes" )
        -- Dynamic type reader: a new List.
      , { auditedPure
            | params = [ PBorrowed ]
            , gcAlloc = GcUnbounded
            , cppAlloc = True
            , evidence = "experimental-kernel-cpp/src/eco-experimental/Dynamic/DynamicExports.cpp:448-459 (reads the type graph, then builds a String or a List)"
        }
      )
    , ( ( "Eco", "Dynamic", "ctorNames" )
        -- Dynamic type reader: a new List.
      , { auditedPure
            | params = [ PBorrowed ]
            , gcAlloc = GcUnbounded
            , cppAlloc = True
            , evidence = "experimental-kernel-cpp/src/eco-experimental/Dynamic/DynamicExports.cpp:462-468 (reads the type graph, then builds a String or a List)"
        }
      )
    , ( ( "Eco", "Dynamic", "ctorArgs" )
        -- Dynamic type reader: a new List.
      , { auditedPure
            | params = [ PBorrowed, PBorrowed ]
            , gcAlloc = GcUnbounded
            , cppAlloc = True
            , evidence = "experimental-kernel-cpp/src/eco-experimental/Dynamic/DynamicExports.cpp:471-478 (reads the type graph, then builds a String or a List)"
        }
      )
    , ( ( "Eco", "Dynamic", "functionArgs" )
        -- Dynamic type reader: a new List.
      , { auditedPure
            | params = [ PBorrowed ]
            , gcAlloc = GcUnbounded
            , cppAlloc = True
            , evidence = "experimental-kernel-cpp/src/eco-experimental/Dynamic/DynamicExports.cpp:481-496 (reads the type graph, then builds a String or a List)"
        }
      )
    , ( ( "Elm", "Utils", "notEqual" )
        -- The export is the negation of `equal`'s, so the audited fields of
        -- this row must match the `equal` row's.
      , { auditedPure
            | params = [ PBorrowed, PBorrowed ]
            , gcAlloc = GcNone
            , cppAlloc = True
            , divergence = Just "inherits equal's function-equality divergence (design_docs/elm-divergence.md 4.1)"
            , evidence = "elm-kernel-cpp/src/core/UtilsExports.cpp:111-113 (= !equalRespectingConstants :94-105; NOT Utils::notEqual at elm-kernel-cpp/src/core/Utils.cpp:799-801, which has no callers)"
        }
      )
    , ( ( "Elm", "Utils", "compare" )
        -- GcNone because each Order result is an embedded constant, so a call
        -- returns one without allocating.
      , { auditedPure
            | params = [ PBorrowed, PBorrowed ]
            , gcAlloc = GcNone
            , cppAlloc = True
            , evidence = "elm-kernel-cpp/src/core/UtilsExports.cpp:13-16; elm-kernel-cpp/src/core/Utils.cpp:451-457 (cmp :302-445, NDEBUG-UB note :214-217); Order singletons initOrderSingletons :33-45 (roots :41-43) called only from elm-kernel-cpp/src/core/UtilsExports.cpp:186-188; runtime/src/allocator/StringOps.hpp:1544-1608"
        }
      )
    , ( ( "Elm", "Utils", "lt" )
      , { auditedPure
            | params = [ PBorrowed, PBorrowed ]
            , gcAlloc = GcNone
            , cppAlloc = True
            , evidence = "elm-kernel-cpp/src/core/UtilsExports.cpp:115-117; elm-kernel-cpp/src/core/Utils.cpp:803-805 (cmp :302)"
        }
      )
    , ( ( "Elm", "Utils", "le" )
      , { auditedPure
            | params = [ PBorrowed, PBorrowed ]
            , gcAlloc = GcNone
            , cppAlloc = True
            , evidence = "elm-kernel-cpp/src/core/UtilsExports.cpp:119-121; elm-kernel-cpp/src/core/Utils.cpp:807-809"
        }
      )
    , ( ( "Elm", "Utils", "gt" )
      , { auditedPure
            | params = [ PBorrowed, PBorrowed ]
            , gcAlloc = GcNone
            , cppAlloc = True
            , evidence = "elm-kernel-cpp/src/core/UtilsExports.cpp:123-125; elm-kernel-cpp/src/core/Utils.cpp:811-813"
        }
      )
    , ( ( "Elm", "Utils", "ge" )
      , { auditedPure
            | params = [ PBorrowed, PBorrowed ]
            , gcAlloc = GcNone
            , cppAlloc = True
            , evidence = "elm-kernel-cpp/src/core/UtilsExports.cpp:127-129; elm-kernel-cpp/src/core/Utils.cpp:815-817"
        }
      )
    , ( ( "Elm", "String", "length" )
      , { auditedPure
            | params = [ PBorrowed ]
            , gcAlloc = GcNone

            -- The only export takes a boxed string and returns an unboxed Int,
            -- so only the argument is guarded; guarding the result would
            -- decline every site.
            , devirt = DevirtAt 1 (ShapeNoUnboxedScalarAt [ 0 ])
            , evidence = "elm-kernel-cpp/src/core/StringExports.cpp:18-27; runtime/src/allocator/StringOps.hpp:239-243"
        }
      )
    , ( ( "Elm", "String", "startsWith" )
      , { auditedPure
            | params = [ PBorrowed, PBorrowed ]
            , gcAlloc = GcUnbounded -- a rope tested again is copied flat (searchHaystack, P8.1 C2)
            , evidence = "elm-kernel-cpp/src/core/StringExports.cpp:109-111; runtime/src/allocator/StringOps.cpp startsWith (searchHaystack: eco_string_flat)"
        }
      )
    , ( ( "Elm", "String", "endsWith" )
      , { auditedPure
            | params = [ PBorrowed, PBorrowed ]
            , gcAlloc = GcUnbounded -- as startsWith (P8.1 C2)
            , evidence = "elm-kernel-cpp/src/core/StringExports.cpp:113-115; runtime/src/allocator/StringOps.cpp endsWith (searchHaystack: eco_string_flat)"
        }
      )
    , ( ( "Elm", "String", "contains" )
      , { auditedPure
            | params = [ PBorrowed, PBorrowed ]
            , gcAlloc = GcNone
            , evidence = "elm-kernel-cpp/src/core/StringExports.cpp:114-116; runtime/src/allocator/StringOps.hpp:645-683 (charAt :410-463 alloc-free)"
        }
      )
    , ( ( "Elm", "Bytes", "getStringWidth" )
      , { auditedPure
            | params = [ PBorrowed ]
            , gcAlloc = GcNone
            , cppAlloc = True -- u16string snapshot
            , evidence = "elm-kernel-cpp/src/bytes/BytesExports.cpp:309-366 (u16string snapshot :330-338)"
        }
      )
    , ( ( "Elm", "Bytes", "width" )
      , { auditedPure
            | params = [ PBorrowed ]
            , gcAlloc = GcNone
            , evidence = "elm-kernel-cpp/src/bytes/BytesExports.cpp:299-301 (raw scalar via elm_bytebuffer_len)"
        }
      )
    , ( ( "Elm", "Bytes", "decodeFailure" )
      , { auditedPure
            | gcAlloc = GcNone
            , evidence = "elm-kernel-cpp/src/bytes/BytesExports.cpp:469-471; runtime/src/allocator/HeapHelpers.hpp:196 (alloc::nothing() = embedded constant)"
        }
      )

    -- Char: a scalar in, a scalar out, a static-table lookup at most; total,
    -- no heap value read or built, no callback (plans/native-perf-gaps-from-jvm-study.md P2.1).
    , ( ( "Elm", "Char", "fromCode" )
      , { auditedPure
            | params = [ PBorrowed ]
            , gcAlloc = GcNone
            , evidence = "elm-kernel-cpp/src/core/CharExports.cpp:12-15 (code points outside 0..0x10FFFF become U+FFFD)"
        }
      )
    , ( ( "Elm", "Char", "toCode" )
      , { auditedPure
            | params = [ PBorrowed ]
            , gcAlloc = GcNone
            , evidence = "elm-kernel-cpp/src/core/CharExports.cpp:23-25 (the low 32 bits of the Char)"
        }
      )
    , ( ( "Elm", "Char", "toLower" )
      , { auditedPure
            | params = [ PBorrowed ]
            , gcAlloc = GcNone
            , evidence = "elm-kernel-cpp/src/core/CharExports.cpp:27-30 (CaseMap::lower, a binary search of a static table); elm-kernel-cpp/src/core/Char.cpp:6-20; runtime/src/allocator/CaseMap.hpp:15-37"
        }
      )
    , ( ( "Elm", "Char", "toUpper" )
      , { auditedPure
            | params = [ PBorrowed ]
            , gcAlloc = GcNone
            , evidence = "elm-kernel-cpp/src/core/CharExports.cpp:32-35 (CaseMap::upper, a binary search of a static table); elm-kernel-cpp/src/core/Char.cpp:6-20; runtime/src/allocator/CaseMap.hpp:15-37"
        }
      )
    , ( ( "Elm", "Char", "toLocaleLower" )
      , { auditedPure
            | params = [ PBorrowed ]
            , gcAlloc = GcNone
            , evidence = "elm-kernel-cpp/src/core/CharExports.cpp:37-40 (toLower); elm-kernel-cpp/src/core/Char.cpp:6-20; runtime/src/allocator/CaseMap.hpp:15-37"
        }
      )
    , ( ( "Elm", "Char", "toLocaleUpper" )
      , { auditedPure
            | params = [ PBorrowed ]
            , gcAlloc = GcNone
            , evidence = "elm-kernel-cpp/src/core/CharExports.cpp:42-45 (toUpper); elm-kernel-cpp/src/core/Char.cpp:6-20; runtime/src/allocator/CaseMap.hpp:15-37"
        }
      )

    -- Audited pure rows that allocate, except `Basics.not` and `Basics.round`.
    , ( ( "Elm", "Basics", "not" )
        -- Returns one of the embedded True and False constants, so nothing is
        -- allocated.
      , { auditedPure
            | params = [ PBorrowed ]
            , gcAlloc = GcNone
            , cppAlloc = False

            -- The only export is boxed at both ends, with no typed variants. A
            -- Bool is never an unboxed scalar, so the guard should never decline
            -- a site; it is there in case that changes.
            , devirt = DevirtAt 1 (ShapeNoUnboxedScalarAt [ 0, -1 ])
            , evidence = "elm-kernel-cpp/src/core/BasicsExports.cpp:Elm_Kernel_Basics_not; elm-kernel-cpp/src/core/Basics.cpp:165-167 (return !a); ExportHelpers.hpp:80-82 (elmTrue/elmFalse are EMBEDDED HPointer constants, so nothing is allocated)"
        }
      )
    , ( ( "Elm", "Basics", "add" )
        -- `lookupSymbol` maps the boxed export and its `_Int` and `_Float`
        -- variants all to this row, so its facts are the boxed export's, which
        -- allocates one box for the result.
      , { auditedPure
            | params = [ PBorrowed, PBorrowed ]
            , gcAlloc = GcFixed 1
            , cppAlloc = False

            -- No guard: an unboxed site calls one of the typed variants.
            , devirt = DevirtAt 2 ShapeAny
            , evidence = "elm-kernel-cpp/src/core/BasicsExports.cpp:Elm_Kernel_Basics_add (boxed root: tag test then boxInt(add_Int ..) / boxFloat(add_Float ..) -- ONE box allocated, no C++ heap, no callback); KernelExports.h declares add_Int/add_Float/add"
        }
      )
    , ( ( "Elm", "Basics", "round" )
      , { auditedPure
            | params = [ PBorrowed ]
            , gcAlloc = GcNone
            , cppAlloc = False

            -- The only export takes and returns unboxed scalars, and the type
            -- has no variables, so a guard would decline every site.
            , devirt = DevirtAt 1 ShapeAny
            , evidence = "elm-kernel-cpp/src/core/BasicsExports.cpp:Elm_Kernel_Basics_round (return Basics::round(x)); KernelExports.h: int64_t Elm_Kernel_Basics_round(double) is the ONLY export -- no Elm heap value is touched"
        }
      )
    , ( ( "Elm", "String", "fromList" )
        -- Counts the list, allocates one string of that length and fills it,
        -- hence GcUnbounded. cppAlloc is set True because only the all-ASCII
        -- path was read in full.
      , { auditedPure
            | params = [ PBorrowed ]
            , gcAlloc = GcUnbounded
            , cppAlloc = True
            , devirt = DevirtAt 1 (ShapeNoUnboxedScalarAt [ 0, -1 ])
            , evidence = "elm-kernel-cpp/src/core/StringExports.cpp:Elm_Kernel_String_fromList; elm-kernel-cpp/src/core/String.cpp:63-81+ (ListCursor count pass, then one exact-size allocation and an allocation-free write walk); sole export (HPtr) -> HPtr"
        }
      )
    , ( ( "Elm", "Json", "wrap" )
        -- POwned with resultAliases = [ 0 ]: a String, Bool or Value returns
        -- as itself, and a finished builder holds the values its cells held.
        -- Finishing a builder allocates in proportion to its size, and an
        -- object's member order is worked out in C++ containers.
      , { auditedPure
            | params = [ POwned ]
            , resultAliases = [ 0 ]
            , gcAlloc = GcUnbounded
            , cppAlloc = True

            -- Typed variants serve unboxed arguments, and every variant returns
            -- a boxed value, so only the result is guarded.
            , devirt = DevirtAt 1 (ShapeNoUnboxedScalarAt [ -1 ])
            , evidence = "elm-kernel-cpp/src/json/JsonExports.cpp:Elm_Kernel_Json_wrap (constants, Strings, Bools and Values return the arg unchanged; a heap Int/Float/Char allocates ONE Custom or String; a builder cell chain is finished by finishArrayBuilder/finishObjectBuilder: RootedSlots + std::vector/unordered_map for member order, one ElmArray per chunk and one Custom per form, sized by the chain). Grep over the whole body: zero eco_apply, zero statics, zero globals"
        }
      )
    , ( ( "Elm", "List", "cons" )
      , { auditedPure
            | gcAlloc = GcFixed 1

            -- The tail and the result must stay boxed: a site that derived an
            -- Int there would call `Elm_Kernel_List_cons_Int` with the tail
            -- list's pointer read as an integer.
            , devirt = DevirtAt 2 (ShapeNoUnboxedScalarAt [ 1, -1 ])
            , evidence = "elm-kernel-cpp/src/core/ListExports.cpp:276-283; runtime/src/allocator/HeapHelpers.hpp:630"
        }
      )
    , ( ( "Elm", "Utils", "append" )
        -- Both arguments owned. Appending strings may keep both operands inside
        -- a rope, and appending lists shares the second list as the result's
        -- tail. Whether a rope is built depends on the lengths at run time,
        -- which one row per kernel cannot express.
      , { auditedPure
            | params = [ POwned, POwned ]
            , resultAliases = [ 0, 1 ]
            , gcAlloc = GcUnbounded
            , cppAlloc = True
            , divergence = Just "unsupported tag pair silently returns the first argument (elm-kernel-cpp/src/core/Utils.cpp:845-846) instead of failing"

            -- The only export is boxed everywhere, with no typed variants, so
            -- both arguments and the result are guarded.
            , devirt = DevirtAt 2 (ShapeNoUnboxedScalarAt [ 0, 1, -1 ])
            , evidence = "elm-kernel-cpp/src/core/Utils.cpp:823-847; runtime/src/allocator/StringOps.hpp:477-537; runtime/src/allocator/ListOps.cpp:262"
        }
      )
    , ( ( "Elm", "List", "reverse" )
      , { auditedPure
            | gcAlloc = GcUnbounded
            , evidence = "elm-kernel-cpp/src/core/ListExports.cpp:651-654; runtime/src/allocator/ListOps.cpp:530"
        }
      )
    , ( ( "Elm", "Bytes", "read_u32" )
      , { auditedPure
            | gcAlloc = GcFixed 1 -- Tuple2
            , evidence = "elm-kernel-cpp/src/bytes/BytesExports.cpp:539-547"
        }
      )
    , ( ( "Elm", "String", "slice" )
      , { auditedPure
            | params = [ PBorrowed, PBorrowed, PBorrowed ]
            , resultAliases = [ 2 ]
            , gcAlloc = GcUnbounded
            , evidence = "elm-kernel-cpp/src/core/StringExports.cpp:56-59; runtime/src/allocator/StringOps.cpp:307-473 (interior views :337/:415, whole-string identity :321)"
        }
      )
    , ( ( "Elm", "String", "cons" )
      , { auditedPure
            | gcAlloc = GcUnbounded
            , evidence = "elm-kernel-cpp/src/core/StringExports.cpp:40-44; runtime/src/allocator/StringOps.hpp:1241-1270"
        }
      )
    , ( ( "Elm", "JsArray", "empty" )
      , { auditedPure
            | gcAlloc = GcFixed 1
            , evidence = "elm-kernel-cpp/src/core/JsArrayExports.cpp:463-466"
        }
      )
    , ( ( "Elm", "JsArray", "initializeFromList" )
      , { auditedPure
            | gcAlloc = GcUnbounded
            , evidence = "elm-kernel-cpp/src/core/JsArrayExports.cpp:649-653 (base export; the ABI variant _Int is :1050, same Mono key)"
        }
      )

    -- Audited pure rows for kernels that build a task. Building the task does
    -- nothing observable; its work happens when the scheduler runs it.
    , ( ( "Elm", "Scheduler", "succeed" )
      , { auditedPure
            | gcAlloc = GcFixed 1

            -- Only allocates the task: it touches no scheduler state and
            -- registers nothing. The only export is boxed at both ends, with no
            -- typed variants, so both are guarded.
            , devirt = DevirtAt 1 (ShapeNoUnboxedScalarAt [ 0, -1 ])
            , evidence = "elm-kernel-cpp/src/core/SchedulerExports.cpp:16-21; runtime/src/platform/Scheduler.cpp:123-126"
        }
      )
    , ( ( "Elm", "Scheduler", "fail" )
      , { auditedPure
            | gcAlloc = GcFixed 1

            -- As for `succeed`.
            , devirt = DevirtAt 1 (ShapeNoUnboxedScalarAt [ 0, -1 ])
            , evidence = "elm-kernel-cpp/src/core/SchedulerExports.cpp:23-28; runtime/src/platform/Scheduler.cpp:139-142"
        }
      )
    , ( ( "Elm", "Scheduler", "andThen" )
        -- HofNo: it stores the callback in the task and never applies it.
      , { auditedPure
            | gcAlloc = GcFixed 1
            , evidence = "elm-kernel-cpp/src/core/SchedulerExports.cpp:30-37; runtime/src/platform/Scheduler.cpp:149-152"
        }
      )
    , ( ( "Elm", "Scheduler", "onError" )
      , { auditedPure
            | gcAlloc = GcFixed 1
            , evidence = "elm-kernel-cpp/src/core/SchedulerExports.cpp:39-46; runtime/src/platform/Scheduler.cpp:154-157"
        }
      )
    , ( ( "Eco", "MVar", "put" )
      , { auditedPure
            | gcAlloc = GcFixed 1
            , evidence = "eco-kernel-cpp/src/eco-kernel/MVarExports.cpp:38-46; eco-kernel-cpp/src/eco-kernel/MVar.cpp:290"
        }
      )
    , ( ( "Eco", "MVar", "read" )
      , { auditedPure
            | gcAlloc = GcFixed 1
            , evidence = "eco-kernel-cpp/src/eco-kernel/MVarExports.cpp:30-32; eco-kernel-cpp/src/eco-kernel/MVar.cpp:264"
        }
      )

    -- Higher-order kernels. Whatever the function value does becomes part of
    -- the call's effect, allocation and totality, so effect and allocation
    -- stay unaudited and totality is never Total.
    -- Each row states HofYes; left as HofUnknown, costClass would answer
    -- CUnknown instead of CHof.
    , ( ( "Elm", "JsArray", "foldl" )
      , { unaudited
            | params = [ PBorrowed, PBorrowed, PBorrowed ]
            , resultAliases = [ 1, 2 ]

            -- Applies the folding function to each element.
            , callsBack = HofYes
            , evidence = "elm-kernel-cpp/src/core/JsArrayExports.cpp:773-775; foldImpl :671 (final accumulator returned by identity when it stayed boxed, :759-761)"
        }
      )
    , ( ( "Elm", "JsArray", "foldr" )
      , { unaudited
            | params = [ PBorrowed, PBorrowed, PBorrowed ]
            , resultAliases = [ 1, 2 ]

            -- Applies the folding function to each element.
            , callsBack = HofYes
            , evidence = "elm-kernel-cpp/src/core/JsArrayExports.cpp:777-779; foldImpl :671"
        }
      )
    , ( ( "Elm", "JsArray", "map" )
      , { unaudited
            | params = [ PBorrowed, PBorrowed ]
            , resultAliases = [ 1 ]

            -- Applies the mapping function to each element.
            , callsBack = HofYes
            , evidence = "elm-kernel-cpp/src/core/JsArrayExports.cpp:655-657"
        }
      )
    , ( ( "Elm", "JsArray", "initialize" )
      , { unaudited
          -- Applies the generating function to each index.
            | callsBack = HofYes
            , evidence = "elm-kernel-cpp/src/core/JsArrayExports.cpp:645-647 (base export; the ABI variant _Int is :1046, same Mono key)"
        }
      )
    , ( ( "Elm", "List", "map2" )
      , { unaudited
            | params = [ PBorrowed, PBorrowed, PBorrowed ]
            , resultAliases = [ 1, 2 ]

            -- Applies the mapping function to each pair of elements.
            , callsBack = HofYes
            , evidence = "elm-kernel-cpp/src/core/ListExports.cpp:592-600; kernelListMapN :432"
        }
      )
    , ( ( "Elm", "List", "sortBy" )
      , { unaudited
            | params = [ PBorrowed, PBorrowed ]
            , resultAliases = [ 1 ]
            , totality = Throws
            , divergence = Just "strict-weak-ordering UB on embedded-constant keys (report 03 #8): the comparator resolves constants to nullptr and relies on Utils::cmp's early returns"

            -- Applies the key function to each element.
            , callsBack = HofYes
            , evidence = "elm-kernel-cpp/src/core/ListExports.cpp:759 (Elm_Kernel_List_sortBy; comparator :805-825); elm-kernel-cpp/src/core/Utils.cpp:305-306 -- anchors refreshed 2026-08-20 (LSS_021 audit)"
        }
      )
    , ( ( "Elm", "List", "sortWith" )
      , { unaudited
            | params = [ PBorrowed, PBorrowed ]
            , resultAliases = [ 1 ]
            , totality = Throws
            , divergence = Just "strict-weak-ordering UB on embedded-constant keys (report 03 #8): the comparator resolves constants to nullptr and relies on Utils::cmp's early returns"

            -- Applies the comparison function in each comparison.
            , callsBack = HofYes
            , evidence = "elm-kernel-cpp/src/core/ListExports.cpp:832 (Elm_Kernel_List_sortWith; comparator :862-878); elm-kernel-cpp/src/core/Utils.cpp:305-306 -- anchors refreshed 2026-08-20 (LSS_021 audit)"
        }
      )
    , ( ( "Elm", "String", "all" )
      , { unaudited
            | params = [ PBorrowed, PBorrowed ]

            -- Applies the predicate to each character.
            , callsBack = HofYes
            , evidence = "elm-kernel-cpp/src/core/StringExports.cpp:305 (snapshotChars copies; fn args are unboxed Chars)"
        }
      )

    -- Unaudited rows that carry the borrow axis. Their C++ bodies have not been
    -- read for effects, so none of them licenses deleting, merging or gc-leaf
    -- marking a call.
    , ( ( "Elm", "JsArray", "length" )
      , { unaudited
            | params = [ PBorrowed ]
            , evidence = "elm-kernel-cpp/src/core/JsArrayExports.cpp:474-478"
        }
      )
    , ( ( "Elm", "JsArray", "unsafeGet" )
        -- The C signature is `unsafeGet index array`, so the array is argument
        -- 1. The result is one of its elements only when elements are boxed.
      , { unaudited
            | params = [ PBorrowed, PBorrowed ]
            , resultAliases = [ 1 ]
            , evidence = "elm-kernel-cpp/src/core/JsArrayExports.cpp:480-485"
        }
      )
    , ( ( "Elm", "Debug", "toString" )
      , { unaudited
            | params = [ PBorrowed ]
            , evidence = "elm-kernel-cpp/src/core/DebugExports.cpp:56"
        }
      )
    , ( ( "Elm", "Bytes", "encode" )
      , { unaudited
            | params = [ PBorrowed ]
            , evidence = "elm-kernel-cpp/src/bytes/BytesExports.cpp:395 (writeEncoder :144)"
        }
      )
    , ( ( "Elm", "Bytes", "decode" )
      , { unaudited
            | params = [ PBorrowed, PBorrowed ]
            , resultAliases = [ 0, 1 ]

            -- Applies the decoder, which is an Elm function value.
            , callsBack = HofYes
            , evidence = "elm-kernel-cpp/src/bytes/BytesExports.cpp:418"
        }
      )
    , ( ( "Elm", "String", "uncons" )
      , { unaudited
            | params = [ PBorrowed ]
            , resultAliases = [ 0 ]
            , evidence = "elm-kernel-cpp/src/core/StringExports.cpp:46-49; runtime/src/allocator/StringOps.cpp:1009"
        }
      )
    , ( ( "Elm", "String", "words" )
      , { unaudited
            | params = [ PBorrowed ]
            , resultAliases = [ 0 ]
            , evidence = "elm-kernel-cpp/src/core/StringExports.cpp:71; elm-kernel-cpp/src/core/String.cpp:286"
        }
      )
    , ( ( "Elm", "String", "trim" )
      , { unaudited
            | params = [ PBorrowed ]
            , resultAliases = [ 0 ]

            -- Registered on an unaudited row, so only the direct call is gained.
            -- The only export is boxed at both ends.
            , devirt = DevirtAt 1 (ShapeNoUnboxedScalarAt [ 0, -1 ])
            , evidence = "elm-kernel-cpp/src/core/StringExports.cpp:91; runtime/src/allocator/StringOps.hpp:878"
        }
      )
    , ( ( "Elm", "String", "toLower" )
      , { unaudited
            | params = [ PBorrowed ]

            -- As for `trim`.
            , devirt = DevirtAt 1 (ShapeNoUnboxedScalarAt [ 0, -1 ])
            , evidence = "elm-kernel-cpp/src/core/StringExports.cpp:86; runtime/src/allocator/StringOps.hpp:801"
        }
      )
    , ( ( "Elm", "String", "toUpper" )
      , { unaudited
            | params = [ PBorrowed ]
            , evidence = "elm-kernel-cpp/src/core/StringExports.cpp:81; runtime/src/allocator/StringOps.hpp:762"
        }
      )
    , ( ( "Elm", "Debug", "log" )
        -- It prints, so the effect is stated, though the base has it already.
      , { unaudited
            | params = [ PBorrowed, PBorrowed ]
            , resultAliases = [ 1 ]
            , callTimeEffect = EffObservableIO
            , evidence = "elm-kernel-cpp/src/core/DebugExports.cpp:26"
        }
      )
    , ( ( "Eco", "Crash", "crash" )
        -- gcAlloc stays GcUnbounded: the body converts the message to a
        -- string, and that code has not been read. A call that never returns
        -- gains nothing from being a gc-leaf.
      , { unaudited
            | params = [ PBorrowed ]
            , callTimeEffect = EffNoreturn
            , totality = MayDiverge
            , divergence = Just "prints to stderr + backtrace then ::exit(1) - never returns"
            , evidence = "eco-kernel-cpp/src/eco-kernel/CrashExports.cpp:9-11; eco-kernel-cpp/src/eco-kernel/Crash.cpp:20-33 (toString :21, fprintf :22/:26, ::exit(1) :30)"
        }
      )

    -- Unaudited rows that exist to record a divergence note: how the C++
    -- kernel differs from the compiler's inline version of the same
    -- operation. They leave params empty, so they carry no borrow modes.
    , ( ( "Elm", "Basics", "modBy" )
        -- Two raw Ints in, a raw Int out; a modulus of 0 (or -1) gives 0, as the
        -- inline lowering does (plans/native-perf-gaps-from-jvm-study.md P2.2).
      , { auditedPure
            | params = [ PBorrowed, PBorrowed ]
            , gcAlloc = GcNone
            , evidence = "elm-kernel-cpp/src/core/BasicsExports.cpp:175-177 (the only export, int64_t in and out); elm-kernel-cpp/src/core/Basics.cpp:91-102; the intrinsic: runtime/src/codegen/Passes/EcoToLLVMArith.cpp:130-172 (IntModByOpLowering)"
        }
      )
    , ( ( "Elm", "Basics", "idiv" )
        -- Two raw Ints in, a raw Int out; a divisor of 0 gives 0, and -1
        -- negates with wrap-around, as the inline lowering does.
      , { auditedPure
            | params = [ PBorrowed, PBorrowed ]
            , gcAlloc = GcNone
            , evidence = "elm-kernel-cpp/src/core/BasicsExports.cpp:171-173 (the only export, int64_t in and out); elm-kernel-cpp/src/core/Basics.cpp:87-89; the intrinsic: runtime/src/codegen/Passes/EcoToLLVMArith.cpp:96-128 (IntDivOpLowering)"
        }
      )
    , ( ( "Elm", "Basics", "remainderBy" )
        -- Two raw Ints in, a raw Int out; a divisor of 0 (or -1) gives 0, as the
        -- inline lowering does.
      , { auditedPure
            | params = [ PBorrowed, PBorrowed ]
            , gcAlloc = GcNone
            , evidence = "elm-kernel-cpp/src/core/BasicsExports.cpp:179-181 (the only export, int64_t in and out); elm-kernel-cpp/src/core/Basics.cpp:104-106; the intrinsic: runtime/src/codegen/Passes/EcoToLLVMArith.cpp:174-201 (IntRemainderByOpLowering)"
        }
      )
    , ( ( "Elm", "Basics", "tan" )
      , { unaudited
            | divergence = Just "C++ is std::tan (elm-kernel-cpp/src/core/Basics.cpp:40-42); the intrinsic composes sin(x)/cos(x) (runtime/src/codegen/Passes/EcoToLLVMArith.cpp:324-337) - differs in the last ulp and at poles."
            , evidence = "elm-kernel-cpp/src/core/Basics.cpp:40-42; runtime/src/codegen/Passes/EcoToLLVMArith.cpp:324-337"
        }
      )

    -- elm/virtual-dom constructors and XSS filters (plans/elm-html-native-kernel.md P8).
    -- Audited pure: no call-time effect, no call back into Elm, total. `params` stays
    -- empty, so the borrow analysis treats every argument as before (no borrow claim).
    -- `lazy*` have no row: they apply their closure (D5).
    , ( ( "Elm", "VirtualDom", "text" )
      , { auditedPure
            | gcAlloc = GcFixed 1
            , evidence = "elm-kernel-cpp/src/virtual-dom/VirtualDomExports.cpp:Elm_Kernel_VirtualDom_text (make: ONE alloc::custom NODE_TEXT over the argument; no statics, no eco_apply)"
        }
      )
    , ( ( "Elm", "VirtualDom", "node" )
      , { auditedPure
            | gcAlloc = GcFixed 1
            , evidence = "elm-kernel-cpp/src/virtual-dom/VirtualDomExports.cpp:Elm_Kernel_VirtualDom_node (make: ONE alloc::custom NODE_ELEMENT over Nothing and the three arguments)"
        }
      )
    , ( ( "Elm", "VirtualDom", "nodeNS" )
      , { auditedPure
            | gcAlloc = GcFixed 2
            , evidence = "elm-kernel-cpp/src/virtual-dom/VirtualDomExports.cpp:Elm_Kernel_VirtualDom_nodeNS (makeNS: alloc::just for the namespace, then ONE alloc::custom NODE_ELEMENT; tag/facts/kids guarded across the first (R2))"
        }
      )
    , ( ( "Elm", "VirtualDom", "keyedNode" )
      , { auditedPure
            | gcAlloc = GcFixed 1
            , evidence = "elm-kernel-cpp/src/virtual-dom/VirtualDomExports.cpp:Elm_Kernel_VirtualDom_keyedNode (make: ONE alloc::custom NODE_KEYED_ELEMENT over Nothing and the three arguments)"
        }
      )
    , ( ( "Elm", "VirtualDom", "keyedNodeNS" )
      , { auditedPure
            | gcAlloc = GcFixed 2
            , evidence = "elm-kernel-cpp/src/virtual-dom/VirtualDomExports.cpp:Elm_Kernel_VirtualDom_keyedNodeNS (makeNS: alloc::just, then ONE alloc::custom NODE_KEYED_ELEMENT)"
        }
      )
    , ( ( "Elm", "VirtualDom", "map" )
      , { auditedPure
            | gcAlloc = GcFixed 1
            , evidence = "elm-kernel-cpp/src/virtual-dom/VirtualDomExports.cpp:Elm_Kernel_VirtualDom_map (make: ONE alloc::custom NODE_MAPPED storing the tagger closure; the closure is never applied)"
        }
      )
    , ( ( "Elm", "VirtualDom", "attribute" )
      , { auditedPure
            | gcAlloc = GcFixed 1
            , evidence = "elm-kernel-cpp/src/virtual-dom/VirtualDomExports.cpp:Elm_Kernel_VirtualDom_attribute (make: ONE alloc::custom FACT_ATTRIBUTE over the two arguments)"
        }
      )
    , ( ( "Elm", "VirtualDom", "attributeNS" )
      , { auditedPure
            | gcAlloc = GcFixed 1
            , evidence = "elm-kernel-cpp/src/virtual-dom/VirtualDomExports.cpp:Elm_Kernel_VirtualDom_attributeNS (make: ONE alloc::custom FACT_ATTRIBUTE_NS over the three arguments)"
        }
      )
    , ( ( "Elm", "VirtualDom", "property" )
      , { auditedPure
            | gcAlloc = GcFixed 1
            , evidence = "elm-kernel-cpp/src/virtual-dom/VirtualDomExports.cpp:Elm_Kernel_VirtualDom_property (make: ONE alloc::custom FACT_PROPERTY over the two arguments)"
        }
      )
    , ( ( "Elm", "VirtualDom", "style" )
      , { auditedPure
            | gcAlloc = GcFixed 1
            , evidence = "elm-kernel-cpp/src/virtual-dom/VirtualDomExports.cpp:Elm_Kernel_VirtualDom_style (make: ONE alloc::custom FACT_STYLE over the two arguments)"
        }
      )
    , ( ( "Elm", "VirtualDom", "on" )
      , { auditedPure
            | gcAlloc = GcFixed 1
            , evidence = "elm-kernel-cpp/src/virtual-dom/VirtualDomExports.cpp:Elm_Kernel_VirtualDom_on (make: ONE alloc::custom FACT_EVENT over the name, the handler and Nil; the handler is never applied)"
        }
      )
    , ( ( "Elm", "VirtualDom", "mapAttribute" )
      , { auditedPure
            | gcAlloc = GcFixed 2
            , evidence = "elm-kernel-cpp/src/virtual-dom/VirtualDomExports.cpp:Elm_Kernel_VirtualDom_mapAttribute (a non-event fact is returned unchanged; an event gets alloc::cons of the tagger onto its tagger list, then ONE alloc::custom FACT_EVENT; the tagger is never applied)"
        }
      )
    , ( ( "Elm", "VirtualDom", "noScript" )
      , { auditedPure
            | gcAlloc = GcFixed 1
            , cppAlloc = True -- copies the string into a std::u16string first (R3)
            , evidence = "elm-kernel-cpp/src/virtual-dom/VirtualDomExports.cpp:Elm_Kernel_VirtualDom_noScript (returns the argument, or one allocStringFromUTF8(\"p\") when Xss::isScriptTag holds)"
        }
      )
    , ( ( "Elm", "VirtualDom", "noOnOrFormAction" )
      , { auditedPure
            | gcAlloc = GcFixed 1
            , cppAlloc = True -- copies the string into a std::u16string first (R3)
            , evidence = "elm-kernel-cpp/src/virtual-dom/VirtualDomExports.cpp:Elm_Kernel_VirtualDom_noOnOrFormAction (returns the argument, or one allocString(\"data-\" ++ key) when Xss::isOnOrFormAction holds)"
        }
      )
    , ( ( "Elm", "VirtualDom", "noInnerHtmlOrFormAction" )
      , { auditedPure
            | gcAlloc = GcFixed 1
            , cppAlloc = True -- copies the string into a std::u16string first (R3)
            , evidence = "elm-kernel-cpp/src/virtual-dom/VirtualDomExports.cpp:Elm_Kernel_VirtualDom_noInnerHtmlOrFormAction (returns the argument, or one allocString(\"data-\" ++ key) when Xss::isInnerHtmlOrFormAction holds)"
        }
      )
    , ( ( "Elm", "VirtualDom", "noJavaScriptUri" )
      , { auditedPure
            | gcAlloc = GcNone
            , cppAlloc = True -- copies the string into a std::u16string first (R3)
            , evidence = "elm-kernel-cpp/src/virtual-dom/VirtualDomExports.cpp:Elm_Kernel_VirtualDom_noJavaScriptUri (returns the argument or the embedded empty-string constant; XssFilters.cpp is pure)"
        }
      )
    , ( ( "Elm", "VirtualDom", "noJavaScriptOrHtmlUri" )
      , { auditedPure
            | gcAlloc = GcNone
            , cppAlloc = True -- copies the string into a std::u16string first (R3)
            , evidence = "elm-kernel-cpp/src/virtual-dom/VirtualDomExports.cpp:Elm_Kernel_VirtualDom_noJavaScriptOrHtmlUri (returns the argument or the embedded empty-string constant; XssFilters.cpp is pure)"
        }
      )
    , ( ( "Elm", "VirtualDom", "noJavaScriptOrHtmlJson" )
      , { auditedPure
            | gcAlloc = GcNone
            , cppAlloc = True -- copies the string into a std::u16string first (R3)
            , evidence = "elm-kernel-cpp/src/virtual-dom/VirtualDomExports.cpp:Elm_Kernel_VirtualDom_noJavaScriptOrHtmlJson (JsonRead::jsToString (no Eco allocation, recursion capped at 256) then the argument, or Elm_Kernel_Json_wrap of the empty-string constant, which returns that constant: a String is its own Value, HEAP_093)"
        }
      )
    ]
