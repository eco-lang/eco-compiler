module Dynamic.Internal exposing
    ( Dynamic, Witness(..), Type(..)
    , from, witnessFor, witnessId, typeIdOf, unsafeValue, isSupported
    , children, childAt, fieldIndex, ctorNameOf, toString
    , typeKind, typeName, typeArgs, fieldNames, fieldTypes, ctorNames, ctorArgs, functionArgs
    , kInt, kFloat, kChar, kString, kBool, kUnit, kList, kArray, kDict, kSet, kTuple, kRecord, kCustom, kFunction, kOpaque, kVar
    )

{-| The types behind `Dynamic` and `Dynamic.Type`, and one annotated wrapper per kernel of
`Eco.Kernel.Dynamic` (plans/dynamic.md). Not exposed by the package.

A `Dynamic` is a heap object the kernel builds (`CTOR_DYNAMIC`, runtime DynamicHeap.hpp): a value with
the id of its type in the program's type graph. A `Witness a` holds the id of `a`; the kernel builds it,
and it is kernel-owned, so the compiler never erases it. A `Type` is an id, built in Elm.

Every wrapper is an annotated top-level function whose body calls the kernel with all its arguments. That
form matters for `from` and `witnessFor`: the compiler gives each specialization of the wrapper the id of
its own type (`Compiler.Monomorphize.DynamicTypes`), which it could not do for a point-free alias, and a
kernel used inline would be bounded by no type at all (TYPE\_KERNEL\_001).

The kind codes (`kInt` ...) must match `kindCode` in system-kernel-cpp
src/eco-system/Dynamic/DynamicExports.cpp.

@docs Dynamic, Witness, Type
@docs from, witnessFor, witnessId, typeIdOf, unsafeValue, isSupported
@docs children, childAt, fieldIndex, ctorNameOf, toString
@docs typeKind, typeName, typeArgs, fieldNames, fieldTypes, ctorNames, ctorArgs, functionArgs
@docs kInt, kFloat, kChar, kString, kBool, kUnit, kList, kArray, kDict, kSet, kTuple, kRecord, kCustom, kFunction, kOpaque, kVar

-}

import Eco.Kernel.Dynamic


{-| A value with its type. The kernel builds it; Elm code never matches on it.
-}
type Dynamic
    = Dynamic


{-| Stands for the type `a`: the id of `a` in the program's type graph.
-}
type Witness a
    = Witness Int


{-| A type: its id in the program's type graph. `==` compares the ids.
-}
type Type
    = Type Int



-- KERNEL WRAPPERS
-- Must stay annotated and eta-expanded (see the module docs).


{-| Wraps `v` with the id of its type. The compiler passes the id.
-}
from : a -> Dynamic
from v =
    Eco.Kernel.Dynamic.from v


{-| The witness of the type `a`. The compiler passes the id of `a`.
-}
witnessFor : () -> Witness a
witnessFor u =
    Eco.Kernel.Dynamic.witnessFor u


{-| The id a witness holds.
-}
witnessId : Witness a -> Int
witnessId (Witness id) =
    id


{-| The id of the type of the value `d` holds.
-}
typeIdOf : Dynamic -> Int
typeIdOf d =
    Eco.Kernel.Dynamic.typeIdOf d


{-| The value `d` holds, at a type the caller has checked by id.
-}
unsafeValue : Dynamic -> a
unsafeValue d =
    Eco.Kernel.Dynamic.unsafeValue d


{-| Whether Dynamic works in this build: True natively, False under JS.
-}
isSupported : Bool
isSupported =
    Eco.Kernel.Dynamic.isSupported


{-| The children of the value `d` holds, each as a Dynamic of its own type: a List's, Array's or Set's
elements, a tuple's slots, a record's fields in name order, a constructor's arguments, a Dict's keys and
values alternately. `[]` for anything else.
-}
children : Dynamic -> List Dynamic
children d =
    Eco.Kernel.Dynamic.children d


{-| Child `i` of `d`, as `children` orders them; `d` itself when there is none.
-}
childAt : Int -> Dynamic -> Dynamic
childAt i d =
    Eco.Kernel.Dynamic.childAt i d


{-| The name-order index of the record field `name` of `d`, or -1.
-}
fieldIndex : String -> Dynamic -> Int
fieldIndex name d =
    Eco.Kernel.Dynamic.fieldIndex name d


{-| The constructor of the custom-type value `d` holds, or `""`.
-}
ctorNameOf : Dynamic -> String
ctorNameOf d =
    Eco.Kernel.Dynamic.ctorNameOf d


{-| `Debug.toString` of the value `d` holds.
-}
toString : Dynamic -> String
toString d =
    Eco.Kernel.Dynamic.toString d


{-| The kind code of the type `id`.
-}
typeKind : Int -> Int
typeKind id =
    Eco.Kernel.Dynamic.typeKind id


{-| The name of the type `id`, with its arguments.
-}
typeName : Int -> String
typeName id =
    Eco.Kernel.Dynamic.typeName id


{-| The type arguments of `id`: a List's, Array's or Set's element type, a Dict's key and value types, a
tuple's slot types, a custom type's arguments.
-}
typeArgs : Int -> List Int
typeArgs id =
    Eco.Kernel.Dynamic.typeArgs id


{-| The field names of the record type `id`, in name order.
-}
fieldNames : Int -> List String
fieldNames id =
    Eco.Kernel.Dynamic.fieldNames id


{-| The field types of the record type `id`, in name order.
-}
fieldTypes : Int -> List Int
fieldTypes id =
    Eco.Kernel.Dynamic.fieldTypes id


{-| The constructor names of the custom type `id`.
-}
ctorNames : Int -> List String
ctorNames id =
    Eco.Kernel.Dynamic.ctorNames id


{-| The argument types of constructor `ctor` (an index into `ctorNames`) of the custom type `id`.
-}
ctorArgs : Int -> Int -> List Int
ctorArgs id ctor =
    Eco.Kernel.Dynamic.ctorArgs id ctor


{-| The argument types, then the result type, of the function type `id`.
-}
functionArgs : Int -> List Int
functionArgs id =
    Eco.Kernel.Dynamic.functionArgs id



-- KIND CODES


{-| -}
kInt : Int
kInt =
    0


{-| -}
kFloat : Int
kFloat =
    1


{-| -}
kChar : Int
kChar =
    2


{-| -}
kString : Int
kString =
    3


{-| -}
kBool : Int
kBool =
    4


{-| -}
kUnit : Int
kUnit =
    5


{-| -}
kList : Int
kList =
    6


{-| -}
kArray : Int
kArray =
    7


{-| -}
kDict : Int
kDict =
    8


{-| -}
kSet : Int
kSet =
    9


{-| -}
kTuple : Int
kTuple =
    10


{-| -}
kRecord : Int
kRecord =
    11


{-| -}
kCustom : Int
kCustom =
    12


{-| -}
kFunction : Int
kFunction =
    13


{-| -}
kOpaque : Int
kOpaque =
    14


{-| -}
kVar : Int
kVar =
    15
