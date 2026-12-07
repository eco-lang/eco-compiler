module Dynamic exposing
    ( Dynamic, Error(..), from, to, toAs, typeOf, isSupported
    , Shape(..), inspect, field, ctorName, elements
    , toString, equal, hash
    )

{-| Values of any type as one type, `Dynamic`, recovered with a type check: Haskell's `Data.Dynamic` for
Elm.

    stored : List Dynamic
    stored =
        [ Dynamic.from 42, Dynamic.from "hello", Dynamic.from { x = 1.5 } ]

    ints : List Int
    ints =
        List.filterMap (Dynamic.to >> Result.toMaybe) stored
    --> [ 42 ]

`from` takes no copy; `to` checks the type by comparing two numbers. A `Dynamic` can also be taken apart
one level at a time (`inspect`, `field`, `ctorName`, `elements`) and printed (`toString`, the text of
`Debug.toString`).

**Native only.** Under the JavaScript backend everything compiles and runs, `isSupported` is `False`, `to`
returns `Err NotSupported`, `inspect` gives `SOpaque`, and `==` compares values without their types.

`==` on two Dynamics is True when they hold values of the same type that are equal: `from 1 == from 1.0`
is False, since `Int` and `Float` are different types.

@docs Dynamic, Error, from, to, toAs, typeOf, isSupported
@docs Shape, inspect, field, ctorName, elements
@docs toString, equal, hash

-}

import Array exposing (Array)
import Dynamic.Internal as Internal
import Dynamic.Type exposing (Type, Witness)
import FNV


{-| A value together with its type.
-}
type alias Dynamic =
    Internal.Dynamic


{-| Why `to` failed: the value has another type, or Dynamic doesn't work in this build (JavaScript).
-}
type Error
    = TypeMismatch { expected : Type, actual : Type }
    | NotSupported


{-| A value as a `Dynamic`, with its type. Native only. Accepts any type, functions included (a function
can then only be inspected, as `SOpaque`).
-}
from : a -> Dynamic
from v =
    Internal.from v


{-| The value, if it has the type the result is used at:

    case Dynamic.to d of
        Ok n ->
            n + 1

        Err _ ->
            0

The type must be concrete and contain no function (or `Cmd`, `Task`, `Decoder` and other types that hold
functions); otherwise it is a compile error. Native only: under JavaScript always `Err NotSupported`.

-}
to : Dynamic -> Result Error a
to d =
    toAs Dynamic.Type.witness d


{-| `to` at the type `w` stands for.
-}
toAs : Witness a -> Dynamic -> Result Error a
toAs w d =
    if not Internal.isSupported then
        Err NotSupported

    else if Internal.witnessId w == Internal.typeIdOf d then
        Ok (Internal.unsafeValue d)

    else
        Err (TypeMismatch { expected = Dynamic.Type.typeOf w, actual = typeOf d })


{-| The type of the value `d` holds.
-}
typeOf : Dynamic -> Type
typeOf d =
    Internal.Type (Internal.typeIdOf d)


{-| Whether Dynamic works in this build: True natively, False under JavaScript.
-}
isSupported : Bool
isSupported =
    Internal.isSupported


{-| One level of a value, its children as Dynamics of their own types. Records list their fields by name;
custom types (including `Maybe` and `Result`) give the constructor's name and arguments. `SOpaque` is a
function, a kernel type (`Cmd`, `Decoder`, `Regex`, `Bytes`, ...), a `Json.Encode.Value`, a `Dynamic`, a
`Witness` or a `Type`, or any value under JavaScript.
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


{-| One level of the value `d` holds.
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


pairs : List a -> List ( a, a )
pairs xs =
    case xs of
        k :: v :: rest ->
            ( k, v ) :: pairs rest

        _ ->
            []


{-| The record field `name` of the value `d` holds, if it is a record with that field.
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


{-| The constructor of the value `d` holds, if it is of a custom type (`Maybe`, `Result` and other custom
types).
-}
ctorName : Dynamic -> Maybe String
ctorName d =
    case Internal.ctorNameOf d of
        "" ->
            Nothing

        n ->
            Just n


{-| The elements of a List, Array or Set, or the slots of a tuple.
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


{-| The value `d` holds as `Debug.toString` prints it. Unlike `Debug.toString` it may be used in
production code.
-}
toString : Dynamic -> String
toString d =
    Internal.toString d


{-| The same as `==`: the same type, and equal values.
-}
equal : Dynamic -> Dynamic -> Bool
equal a b =
    a == b


{-| A hash of the value and its type, consistent with `==`. Type ids are numbered per build, so the hash
is not stable from one build of a program to the next.
-}
hash : Dynamic -> Int
hash d =
    FNV.hash d
