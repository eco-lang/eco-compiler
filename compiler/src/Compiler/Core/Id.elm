module Compiler.Core.Id exposing (Id, toComparable, fromComparable, first, succ, advance)

{-| An integer identity is easily mistaken for an identity of another kind,
because both are plain numbers. This module gives each kind of identity a type
of its own.

An `Id a` is an identity of kind `a`. The `a` is a phantom type: a type
parameter that no value carries, used only to tell kinds apart. The compiler
rejects an `Id` of one kind where an `Id` of another kind is expected.

Ids are usually made from an _id supply_, a sequence that starts at some id,
normally `first`, and advances with `succ`. Ids taken in turn from one supply,
each the `succ` of the one before, are all distinct. Nothing here ties an id to
a supply: two supplies of the same kind that start at the same id produce the
same ids, and applying `succ` twice to one id gives the same id twice. Keeping
the ids of a kind unique is up to whoever holds the supply.

An id can also be turned into a plain `Int` with `toComparable` and made from
one with `fromComparable`, which accepts any number.

@docs Id, toComparable, fromComparable, first, succ, advance

-}


{-| An identity of kind `a`, made by `first` and `succ`, or from any number by
`fromComparable`.

Two ids of the same kind are `==` exactly when `toComparable` gives the same
number for both. An `Id` is not `comparable`, so it cannot itself be a `Dict`
key or be sorted; `toComparable` provides that.

-}
type Id a
    = Id Int


{-| Returns the number of the given id, for use as a `Dict` key or a `Set`
member. It is 0 for `first`, and each `succ` adds 1. It is negative for an id
made by `fromComparable` from a negative number.

The kind is lost: ids of different kinds can give the same `Int`.

-}
toComparable : Id a -> Int
toComparable (Id n) =
    n


{-| Returns the id whose `toComparable` is `n`.

Any number is accepted, including a negative one, which no supply starting at
`first` reaches. Nothing checks that the id is in use, or that `n` came from an
id of the same kind.

-}
fromComparable : Int -> Id a
fromComparable n =
    Id n


{-| The id a supply normally starts from, of whatever kind is needed. Its
`toComparable` is 0.
-}
first : Id a
first =
    Id 0


{-| Returns the id one step after the given one.
-}
succ : Id a -> Id a
succ (Id n) =
    Id (n + 1)


{-| Returns the id that is `step` steps after the given one, for supplies that
share the numbers between them: each takes every `step`th number and starts at
another one below `step`.
-}
advance : Int -> Id a -> Id a
advance step (Id n) =
    Id (n + step)
