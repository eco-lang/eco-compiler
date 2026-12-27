module Types exposing (Captured(..), Carried(..), Decoded(..), Encoded(..), FieldKind(..), Found(..), Inner(..), NewCtor(..), Payload(..), ResultOnly(..), SecondCtor(..), Shown(..))

{-| The types whose layout the edits of `test/layout-set/edits.json` change. Each edit changes one of
them, here and where `Make` builds its values, and not the module that reads it.
-}


{-| An enum that gets another constructor.
-}
type Carried
    = Red
    | Blue


{-| A tagged union, because `Named` is one field of a boxed type. With an `Int` field in `Named` no
constructor can be bare, and it is an ordinary union.
-}
type NewCtor
    = Named String
    | Sized Int
    | Blank


{-| A type with one constructor, which gets a second one.
-}
type SecondCtor
    = Only Int Int


{-| A type with one constructor, whose first field gets another kind.
-}
type FieldKind
    = Fields Int Int


{-| The field of a constructor in `BuildType`. That type is a tagged union as long as `Inner` has no
constructor without fields.
-}
type Inner
    = Inner Int Int


{-| A nullable type. A `Maybe Payload` is nullable too, and its null word depends on the words that a
`Payload` can be: a String can be the Empty constant, a tuple can not.
-}
type Payload
    = None
    | Some String


{-| As `Payload`.
-}
type Found
    = NotFound
    | Found String


{-| As `FieldKind`.
-}
type ResultOnly
    = ResultOnly Int Int


{-| As `FieldKind`.
-}
type Captured
    = Captured Int Int


{-| As `FieldKind`.
-}
type Encoded
    = Encoded Int Int


{-| As `NewCtor`.
-}
type Decoded
    = DNamed String
    | DSized Int


{-| An enum that gets another constructor.
-}
type Shown
    = On
    | Off
