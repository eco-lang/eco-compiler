module Dynamic.Type exposing
    ( Type, Witness, witness, typeOf
    , TypeDesc(..), Field, Ctor, describe, name
    )

{-| Types as values: a `Type` stands for one type of the running program, and `describe` takes it apart one
level at a time. **Native only**: under the JavaScript backend every type describes as
`TOpaque { name = "<unknown>", args = [] }`.

    shape : Witness Shape
    shape =
        witness

    describe (typeOf shape)
    --> TCustom { name = "Main.Shape", args = [], ctors = [ { name = "Circle", args = [ ... ] }, ... ] }

Elm has no inline type annotations, so a witness gets its type from a top-level or `let` annotation, as
`shape` above, or by inference from a signature.

Type aliases are expanded: a record type alias describes as its record. A `Type` is valid only in the
program that made it: the ids are numbered per build.

@docs Type, Witness, witness, typeOf
@docs TypeDesc, Field, Ctor, describe, name

-}

import Dynamic.Internal as Internal


{-| A type of the running program. `==` on two `Type`s says whether they are the same type.
-}
type alias Type =
    Internal.Type


{-| Stands for the type `a`.
-}
type alias Witness a =
    Internal.Witness a


{-| The witness of the type `a`, which comes from an annotation or inference. Native only: under JavaScript
every witness stands for an unknown type.

`a` must be a concrete type without functions: a witness of a type with a function in it (or a `Cmd`,
`Task`, `Decoder` or other type whose values hold functions), or of an unresolved type variable, is a
compile error.

-}
witness : Witness a
witness =
    Internal.witnessFor ()


{-| The type a witness stands for.
-}
typeOf : Witness a -> Type
typeOf w =
    Internal.Type (Internal.witnessId w)


{-| One level of a type. Records list their fields by name; custom types include `Maybe` and `Result`.
`TOpaque` is a kernel type whose values cannot be taken apart (`Cmd`, `Decoder`, `Regex`, `Bytes`, ...),
and also `Json.Encode.Value`, `Dynamic`, `Witness` and `Type`. `TVar` is a type variable nothing fixed,
such as the element type of `[]`.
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


{-| A record field.
-}
type alias Field =
    { name : String, type_ : Type }


{-| A constructor of a custom type.
-}
type alias Ctor =
    { name : String, args : List Type }


{-| One level of the type `t`.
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


{-| The name of the type `t`, qualified, with its arguments: `"Dict.Dict String (List Main.Shape)"`.
Aliases are expanded, so a record type alias shows its record.
-}
name : Type -> String
name (Internal.Type id) =
    Internal.typeName id
