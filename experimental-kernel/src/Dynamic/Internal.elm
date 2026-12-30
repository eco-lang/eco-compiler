module Dynamic.Internal exposing
    ( Dynamic, Witness(..), Type(..)
    , from, witnessFor, witnessId, typeIdOf, unsafeValue, isSupported
    , children, childAt, fieldIndex, ctorNameOf, toString
    , typeKind, typeName, typeArgs, fieldNames, fieldTypes, ctorNames, ctorArgs, functionArgs
    , kInt, kFloat, kChar, kString, kBool, kUnit, kList, kArray, kDict, kSet, kTuple, kRecord, kCustom, kFunction, kOpaque, kVar
    )

{-| Recovering a value of unknown type, or taking one apart, needs its type at run time, and a way
to read it at a type the compiler has not checked. Users of the package must not have the second,
so the types and kernel calls for both are in this module, which the package does not expose.

It rests on the program's _type graph_: a table, made by the compiler, that describes the types of
the program. A type is named by its _type id_, an `Int`, whose numbering belongs to one build of the
program. What kind of type an id names is told by its _kind code_, one of the constants
[`kInt`](#kInt) to [`kVar`](#kVar).

The JavaScript backend has no type graph. There [`isSupported`](#isSupported) is `False`, the id of
every value and witness is 0, `typeKind` gives `kOpaque`, and the functions that return a list give
`[]`.

Each function over a kernel is annotated and calls the kernel with all its arguments.
[`from`](#from) and [`witnessFor`](#witnessFor) depend on this. In a build with a type graph the
compiler specializes them to the types they are used at, and in each copy passes the kernel the id
of that copy's type. It takes the type from the kernel call, and crashes if either kernel is used
without being called.

The kind codes must match `KindCode` in `src/eco-experimental/Dynamic/DynamicExports.cpp`, the `K_`
constants in `jvm/src/eco/kernel/experimental/Dynamic.java` and the code `typeKind` returns in
`src/Eco/Kernel/Dynamic.js`.

@docs Dynamic, Witness, Type
@docs from, witnessFor, witnessId, typeIdOf, unsafeValue, isSupported
@docs children, childAt, fieldIndex, ctorNameOf, toString
@docs typeKind, typeName, typeArgs, fieldNames, fieldTypes, ctorNames, ctorArgs, functionArgs
@docs kInt, kFloat, kChar, kString, kBool, kUnit, kList, kArray, kDict, kSet, kTuple, kRecord, kCustom, kFunction, kOpaque, kVar

-}

import Eco.Kernel.Dynamic


{-| A value of any type, together with its type.

[`from`](#from) makes one of a value, and [`children`](#children) and [`childAt`](#childAt) give
the parts of one. [`unsafeValue`](#unsafeValue) gives the value back.

-}
type Dynamic
    = Dynamic


{-| A value that stands for the type `a`, holding its type id. The kernels build one with this
layout, so the declaration must not change.
-}
type Witness a
    = Witness Int


{-| A type of the running program, held as its type id. `==` compares the ids.
-}
type Type
    = Type Int



-- KERNEL WRAPPERS
-- Must stay annotated, with every argument written out (see the module docs).


{-| Returns `v` together with the id of its type, which the compiler passes to the kernel.
-}
from : a -> Dynamic
from v =
    Eco.Kernel.Dynamic.from v


{-| Returns the witness of the type `a`, whose id the compiler passes to the kernel.
-}
witnessFor : () -> Witness a
witnessFor u =
    Eco.Kernel.Dynamic.witnessFor u


{-| Returns the id of the type a witness stands for.
-}
witnessId : Witness a -> Int
witnessId (Witness id) =
    id


{-| Returns the id of the type of the value `d` holds.
-}
typeIdOf : Dynamic -> Int
typeIdOf d =
    Eco.Kernel.Dynamic.typeIdOf d


{-| Returns the value `d` holds, at whatever type the result is used at. Nothing here checks that it
is the value's own type, so the caller must know that it is.
-}
unsafeValue : Dynamic -> a
unsafeValue d =
    Eco.Kernel.Dynamic.unsafeValue d


{-| Whether this build has a type graph: `True` in native and JVM builds, `False` in JavaScript
ones.
-}
isSupported : Bool
isSupported =
    Eco.Kernel.Dynamic.isSupported


{-| Returns the children of the value `d` holds, each as a `Dynamic` of its own type: the elements
of a `List`, `Array` or `Set`, the slots of a tuple, the fields of a record in name order, the
arguments of a constructor, or the keys and values of a `Dict` alternately. A `Hashed` of eco/system
has the children of the value in it. Any other value has none.
-}
children : Dynamic -> List Dynamic
children d =
    Eco.Kernel.Dynamic.children d


{-| Returns child `i` of `d`, counting from 0 in the order of `children`, or `d` itself when there
is no such child.
-}
childAt : Int -> Dynamic -> Dynamic
childAt i d =
    Eco.Kernel.Dynamic.childAt i d


{-| Returns the index in `children` of the record field `name` of `d`, or -1 when there is no such
field.
-}
fieldIndex : String -> Dynamic -> Int
fieldIndex name d =
    Eco.Kernel.Dynamic.fieldIndex name d


{-| Returns the name of the constructor of the value `d` holds, or `""` when its type is not of kind
[`kCustom`](#kCustom). For a `Hashed` of eco/system the answer is that for the value in it.
-}
ctorNameOf : Dynamic -> String
ctorNameOf d =
    Eco.Kernel.Dynamic.ctorNameOf d


{-| Returns the value `d` holds as text, as `Debug.toString` prints it.
-}
toString : Dynamic -> String
toString d =
    Eco.Kernel.Dynamic.toString d


{-| Returns the kind code of the type `id`.
-}
typeKind : Int -> Int
typeKind id =
    Eco.Kernel.Dynamic.typeKind id


{-| Returns the type `id` as text, with its arguments, such as `"List Int"`. The name of a custom
type is qualified by its module. In a JavaScript build the text is `"<unknown>"`.
-}
typeName : Int -> String
typeName id =
    Eco.Kernel.Dynamic.typeName id


{-| Returns the ids of the type arguments of the type `id`: the element type of a `List`, `Array` or
`Set`, the key and value types of a `Dict`, the slot types of a tuple, or the arguments of a custom
type. A record and a function have none here: see [`fieldTypes`](#fieldTypes) and
[`functionArgs`](#functionArgs).
-}
typeArgs : Int -> List Int
typeArgs id =
    Eco.Kernel.Dynamic.typeArgs id


{-| Returns the field names of the record type `id`, in name order.
-}
fieldNames : Int -> List String
fieldNames id =
    Eco.Kernel.Dynamic.fieldNames id


{-| Returns the ids of the field types of the record type `id`, in the order of `fieldNames`.
-}
fieldTypes : Int -> List Int
fieldTypes id =
    Eco.Kernel.Dynamic.fieldTypes id


{-| Returns the constructor names of the custom type `id`.
-}
ctorNames : Int -> List String
ctorNames id =
    Eco.Kernel.Dynamic.ctorNames id


{-| Returns the ids of the argument types of one constructor of the custom type `id`. `ctor` is its
index in `ctorNames`; the result is `[]` when there is none at that index.
-}
ctorArgs : Int -> Int -> List Int
ctorArgs id ctor =
    Eco.Kernel.Dynamic.ctorArgs id ctor


{-| Returns the ids of the argument types of the function type `id`, followed by that of its result
type.
-}
functionArgs : Int -> List Int
functionArgs id =
    Eco.Kernel.Dynamic.functionArgs id



-- KIND CODES


{-| The kind code of `Int`.
-}
kInt : Int
kInt =
    0


{-| The kind code of `Float`.
-}
kFloat : Int
kFloat =
    1


{-| The kind code of `Char`.
-}
kChar : Int
kChar =
    2


{-| The kind code of `String`.
-}
kString : Int
kString =
    3


{-| The kind code of `Bool`.
-}
kBool : Int
kBool =
    4


{-| The kind code of the unit type `()`.
-}
kUnit : Int
kUnit =
    5


{-| The kind code of a `List`.
-}
kList : Int
kList =
    6


{-| The kind code of an `Array`.
-}
kArray : Int
kArray =
    7


{-| The kind code of a `Dict`.
-}
kDict : Int
kDict =
    8


{-| The kind code of a `Set`.
-}
kSet : Int
kSet =
    9


{-| The kind code of a tuple.
-}
kTuple : Int
kTuple =
    10


{-| The kind code of a record.
-}
kRecord : Int
kRecord =
    11


{-| The kind code of a custom type that has no code of its own and is not opaque, such as `Maybe`.
-}
kCustom : Int
kCustom =
    12


{-| The kind code of a function type.
-}
kFunction : Int
kFunction =
    13


{-| The kind code of an opaque type, one whose values are not taken apart, such as `Bytes` or
`Json.Encode.Value`.
-}
kOpaque : Int
kOpaque =
    14


{-| The kind code of a type variable that nothing fixed, such as the element type of `[]`.
-}
kVar : Int
kVar =
    15
