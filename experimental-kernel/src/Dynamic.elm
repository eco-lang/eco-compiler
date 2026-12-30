module Dynamic exposing
    ( Dynamic, Error(..), from, to, toAs, typeOf, isSupported
    , Shape(..), inspect, field, ctorName, elements
    , toString, equal
    , Type, Witness, witness, witnessType
    , TypeDesc(..), Field, Ctor, describe, typeName
    )

{-| An Elm program does not normally know the types of its values when it runs, so values of
different types cannot share a list, or pass through code that does not name their types and be
recovered afterwards. This module keeps a value's type beside it. The two together are a `Dynamic`,
whatever the type of the value, and the value comes back out only at its own type:

    stored : List Dynamic
    stored =
        [ Dynamic.from 42, Dynamic.from "hello", Dynamic.from { x = 1.5 } ]

    ints : List Int
    ints =
        List.filterMap (Dynamic.to >> Result.toMaybe) stored
    --> [ 42 ]

`from` does not copy the value, and the check in `to` takes the same short time whatever the type. A
`Dynamic` can also be taken apart one level at a time, without knowing its type beforehand, and
printed.

**Native and JVM builds only.** They have a table of the program's types, which a JavaScript build
does not have. In a JavaScript build `isSupported` is `False`, `to` returns `Err NotSupported` and
`inspect` gives `SOpaque`.

`==` on two Dynamics is `True` when they hold values of the same type that are equal, so
`from 1 == from 1.0` is `False`: one holds an `Int` and the other a `Float`. A JavaScript build
compares the values without their types.

@docs Dynamic, Error, from, to, toAs, typeOf, isSupported
@docs Shape, inspect, field, ctorName, elements
@docs toString, equal


## Types as values

A `Type` stands for one type of the running program, and `describe` takes it apart one level at a
time. To name a type without having a value of it, use a _witness_: a `Witness a` stands for the
type `a`, which an annotation or type inference decides.

    shape : Witness Shape
    shape =
        witness

    describe (witnessType shape)

Elm has no inline type annotations, so a witness gets its type from a top-level or `let` annotation,
as `shape` above, or from a signature. Type aliases are expanded: a record type alias describes as
its record. A `Type` is valid only in the build of the program that made it. In a JavaScript build
every type describes as `TOpaque { name = "<unknown>", args = [] }`, and all `Type`s are equal.

@docs Type, Witness, witness, witnessType
@docs TypeDesc, Field, Ctor, describe, typeName

-}

import Array exposing (Array)
import Dynamic.Internal as Internal


{-| A value of any type, together with its type. `from` makes one, and `to` gives the value back at
its own type and at no other.
-}
type alias Dynamic =
    Internal.Dynamic


{-| The reason `to` or `toAs` gave no value.

`TypeMismatch` means that the value has another type. `expected` is the type that was asked for, and
`actual` is the type of the value.

`NotSupported` means that this is a JavaScript build, where `isSupported` is `False`.

-}
type Error
    = TypeMismatch { expected : Type, actual : Type }
    | NotSupported


{-| Returns `v` together with its type. `v` can be of any type, but a value whose type contains a
function cannot be recovered with `to`.
-}
from : a -> Dynamic
from v =
    Internal.from v


{-| Returns the value `d` holds, if its type is the one the result is used at:

    case Dynamic.to d of
        Ok n ->
            n + 1

        Err _ ->
            0

In a native or JVM build the type must be one that `witness` accepts, or the program does not
compile. In a JavaScript build the result is `Err NotSupported`.

-}
to : Dynamic -> Result Error a
to d =
    toAs witness d


{-| Returns the value `d` holds, if its type is the one `w` stands for. It is `to` with the type given
as an argument.
-}
toAs : Witness a -> Dynamic -> Result Error a
toAs w d =
    if not Internal.isSupported then
        Err NotSupported

    else if Internal.witnessId w == Internal.typeIdOf d then
        Ok (Internal.unsafeValue d)

    else
        Err (TypeMismatch { expected = witnessType w, actual = typeOf d })


{-| Returns the type of the value `d` holds.
-}
typeOf : Dynamic -> Type
typeOf d =
    Internal.Type (Internal.typeIdOf d)


{-| Whether this build keeps the types of values: `True` in native and JVM builds, `False` in
JavaScript ones.
-}
isSupported : Bool
isSupported =
    Internal.isSupported


{-| One level of a value: what kind of value it is, with the values directly inside it as Dynamics
of their own types.

`SInt`, `SFloat`, `SChar`, `SString` and `SBool` carry the value itself, and `SUnit` is `()`.

`SList`, `SArray` and `SSet` carry the elements, and `STuple` the slots in order. `SDict` carries
pairs of a key and its value.

`SRecord` carries the fields with their names, in name order.

`SCustom` is a value of a custom type, `Maybe` and `Result` among them. It carries the name of the
constructor, without its module, and the constructor's arguments. For a `Hashed` of eco/system these
are the name and the children of the value in it, and the name is `""` when that value is not of a
custom type.

`SOpaque` is a value that is not taken apart. Among these are functions, `Json.Encode.Value`,
`Bytes`, `Dynamic`, `Witness`, `Type`, and types implemented outside Elm such as `Cmd`, `Decoder` and
`Regex`. In a JavaScript build it stands for a value of any type.

-}
type Shape
    = SInt Int
    | SFloat Float
    | SChar Char
    | SString String
    | SBool Bool
    | SUnit
    | SList (List Dynamic)
    | SArray (Array Dynamic)
    | STuple (List Dynamic)
    | SRecord (List ( String, Dynamic ))
    | SCustom String (List Dynamic)
    | SDict (List ( Dynamic, Dynamic ))
    | SSet (List Dynamic)
    | SOpaque


{-| Returns one level of the value `d` holds. In a JavaScript build the result is `SOpaque`.
-}
inspect : Dynamic -> Shape
inspect d =
    let
        id =
            Internal.typeIdOf d

        kind =
            Internal.typeKind id
    in
    if not Internal.isSupported then
        SOpaque

    else if kind == Internal.kInt then
        SInt (Internal.unsafeValue d)

    else if kind == Internal.kFloat then
        SFloat (Internal.unsafeValue d)

    else if kind == Internal.kChar then
        SChar (Internal.unsafeValue d)

    else if kind == Internal.kString then
        SString (Internal.unsafeValue d)

    else if kind == Internal.kBool then
        SBool (Internal.unsafeValue d)

    else if kind == Internal.kUnit then
        SUnit

    else if kind == Internal.kList then
        SList (Internal.children d)

    else if kind == Internal.kArray then
        SArray (Array.fromList (Internal.children d))

    else if kind == Internal.kTuple then
        STuple (Internal.children d)

    else if kind == Internal.kRecord then
        SRecord (List.map2 Tuple.pair (Internal.fieldNames id) (Internal.children d))

    else if kind == Internal.kCustom then
        SCustom (Internal.ctorNameOf d) (Internal.children d)

    else if kind == Internal.kDict then
        SDict (pairs (Internal.children d))

    else if kind == Internal.kSet then
        SSet (Internal.children d)

    else
        SOpaque


{-| Groups `xs` into pairs, the first element with the second and so on. An element left over at the
end is dropped.
-}
pairs : List a -> List ( a, a )
pairs xs =
    case xs of
        k :: v :: rest ->
            ( k, v ) :: pairs rest

        _ ->
            []


{-| Returns the field `name` of the record `d` holds, or `Nothing` when `d` does not hold a record
with that field. A record in a `Hashed` of eco/system counts too. In a JavaScript build the result
is `Nothing`.
-}
field : String -> Dynamic -> Maybe Dynamic
field name d =
    let
        i =
            Internal.fieldIndex name d
    in
    if i < 0 then
        Nothing

    else
        Just (Internal.childAt i d)


{-| Returns the name of the constructor of the value `d` holds, without its module, or `Nothing` when
the value is not one that `inspect` gives as `SCustom`. For a `Hashed` of eco/system the answer is
that for the value in it. In a JavaScript build the result is `Nothing`.
-}
ctorName : Dynamic -> Maybe String
ctorName d =
    case Internal.ctorNameOf d of
        "" ->
            Nothing

        n ->
            Just n


{-| Returns the elements of the `List`, `Array` or `Set` that `d` holds, or the slots of the tuple.
The result is `Nothing` for any other value, a `Dict` included, and in a JavaScript build.
-}
elements : Dynamic -> Maybe (List Dynamic)
elements d =
    let
        kind =
            Internal.typeKind (Internal.typeIdOf d)
    in
    if Internal.isSupported && (kind == Internal.kList || kind == Internal.kArray || kind == Internal.kSet || kind == Internal.kTuple) then
        Just (Internal.children d)

    else
        Nothing


{-| Returns the value `d` holds as text, as `Debug.toString` prints it. Unlike `Debug.toString`, it is
accepted in an optimized build, but an optimized JavaScript build prints `<internals>` for every
value.
-}
toString : Dynamic -> String
toString d =
    Internal.toString d


{-| Returns `a == b`: whether the two hold equal values of the same type. A JavaScript build compares
the values without their types.
-}
equal : Dynamic -> Dynamic -> Bool
equal a b =
    a == b



-- TYPES AS VALUES


{-| A type of the running program. `typeOf` gives the type of a value, `witnessType` that of a
witness, and `describe` the types inside another. In native and JVM builds, `==` on two `Type`s says
whether they are the same type.
-}
type alias Type =
    Internal.Type


{-| A value that stands for the type `a`. It says which type is meant where there is no value of that
type to show it. `witness` makes one.
-}
type alias Witness a =
    Internal.Witness a


{-| The witness of the type `a`, which an annotation or type inference decides.

In a native or JVM build, `a` must be a type with no function in it and no type variable that is
left open. Anything else is a compile error. `Cmd`, `Task`, `Decoder` and some other types count as
functions here, because their values hold functions. In a JavaScript build every witness stands for
the same unknown type.

-}
witness : Witness a
witness =
    Internal.witnessFor ()


{-| Returns the type `w` stands for.
-}
witnessType : Witness a -> Type
witnessType w =
    Internal.Type (Internal.witnessId w)


{-| One level of a type: what kind of type it is, with the types directly inside it.

`TInt`, `TFloat`, `TChar`, `TString`, `TBool` and `TUnit` have nothing inside.

`TList`, `TArray` and `TSet` carry the type of the elements, `TDict` those of the keys and the
values, and `TTuple` those of the slots in order.

`TRecord` carries the fields in name order.

`TCustom` is a custom type, `Maybe` and `Result` among them. Its `name` is the text `typeName` gives,
type arguments included, such as `"Maybe.Maybe Int"`. `args` holds the type arguments, and `ctors`
the constructors.

`TFunction` carries the types of the arguments, then the type of the result.

`TOpaque` is a type whose values are not taken apart, such as `Bytes`, `Cmd` or `Json.Encode.Value`.
Its `name` and `args` are as for `TCustom`. In a JavaScript build it stands for any type.

`TVar` is a type variable that nothing fixed, such as the element type of `[]`.

-}
type TypeDesc
    = TInt
    | TFloat
    | TChar
    | TString
    | TBool
    | TUnit
    | TList Type
    | TArray Type
    | TDict Type Type
    | TSet Type
    | TTuple (List Type)
    | TRecord (List Field)
    | TCustom { name : String, args : List Type, ctors : List Ctor }
    | TFunction (List Type) Type
    | TOpaque { name : String, args : List Type }
    | TVar


{-| A field of a record type: its name and its type.
-}
type alias Field =
    { name : String, type_ : Type }


{-| A constructor of a custom type. `name` is without the module, and `args` holds the types of the
constructor's arguments, with the type's own arguments filled in.
-}
type alias Ctor =
    { name : String, args : List Type }


{-| Returns one level of a type. In a JavaScript build the result is
`TOpaque { name = "<unknown>", args = [] }`.
-}
describe : Type -> TypeDesc
describe (Internal.Type id) =
    let
        kind =
            Internal.typeKind id

        args =
            List.map Internal.Type (Internal.typeArgs id)

        argAt i =
            Maybe.withDefault (Internal.Type id) (List.head (List.drop i args))
    in
    if kind == Internal.kInt then
        TInt

    else if kind == Internal.kFloat then
        TFloat

    else if kind == Internal.kChar then
        TChar

    else if kind == Internal.kString then
        TString

    else if kind == Internal.kBool then
        TBool

    else if kind == Internal.kUnit then
        TUnit

    else if kind == Internal.kList then
        TList (argAt 0)

    else if kind == Internal.kArray then
        TArray (argAt 0)

    else if kind == Internal.kDict then
        TDict (argAt 0) (argAt 1)

    else if kind == Internal.kSet then
        TSet (argAt 0)

    else if kind == Internal.kTuple then
        TTuple args

    else if kind == Internal.kRecord then
        TRecord
            (List.map2 (\n t -> { name = n, type_ = Internal.Type t })
                (Internal.fieldNames id)
                (Internal.fieldTypes id)
            )

    else if kind == Internal.kCustom then
        TCustom
            { name = Internal.typeName id
            , args = args
            , ctors =
                List.indexedMap
                    (\i n -> { name = n, args = List.map Internal.Type (Internal.ctorArgs id i) })
                    (Internal.ctorNames id)
            }

    else if kind == Internal.kFunction then
        let
            all =
                List.map Internal.Type (Internal.functionArgs id)
        in
        TFunction (List.take (List.length all - 1) all) (Maybe.withDefault (Internal.Type id) (List.head (List.drop (List.length all - 1) all)))

    else if kind == Internal.kOpaque then
        TOpaque { name = Internal.typeName id, args = args }

    else
        TVar


{-| Returns a type as text, with its arguments, such as `"Dict.Dict String (List Main.Shape)"`. The
name of a custom type is qualified by its module. Aliases are expanded, so a record type alias shows
its record. In a JavaScript build the text is `"<unknown>"`.
-}
typeName : Type -> String
typeName (Internal.Type id) =
    Internal.typeName id
