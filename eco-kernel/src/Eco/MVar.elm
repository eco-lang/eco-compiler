module Eco.MVar exposing
    ( MVar(..)
    , new, read, take, put, drop
    )

{-| Elm processes share no variables, and this module gives them a way to hand
values to one another and to wait for one another.

An _MVar_ is a cell that is either empty or holds one value. `put` fills an empty
one, `take` empties a full one, and `read` looks at the value and leaves it there.
An operation that finds the MVar in the wrong state waits until another process
changes it: `read` and `take` wait while it is empty, and `put` waits while it is
full. Only the process that runs the operation waits; others go on running.

The MVar hands over the value itself, and nothing is converted to or from bytes.
The encoder and decoder arguments are not used.

An MVar keeps its value until the value is taken or the MVar is dropped, so one
that is no longer needed should be given to `drop`.

`read`, `take` and `put` fail with an `IOError` (an `OtherIOError` whose
message is `MVar not found: <id>`) when the MVar was dropped, or was never
made by `new`. `new` and `drop` cannot fail, so their error type is free.


# Types

@docs MVar


# Operations

@docs new, read, take, put, drop

-}

import Bytes.Decode
import Bytes.Encode
import Eco.IO.Error as IOErr exposing (IOError)
import Eco.Kernel.MVar
import Task exposing (Task)


{-| A reference to a cell that is either empty or holds one value of type `a`.

The `Int` is the number `new` gave the cell. The constructor is exposed, so an
`MVar` can be made from any `Int` and for any `a`. `read`, `take` and `put` fail
when no cell has that number, but nothing checks that the value has that type.

-}
type MVar a
    = MVar Int


{-| A task that creates an empty MVar, a new one each time it is run.
-}
new : Task x (MVar a)
new =
    Eco.Kernel.MVar.new
        |> Task.map MVar


{-| Reads the value of an MVar and leaves it there. Waits while the MVar is empty.
Fails when there is no such MVar. The decoder is not used.
-}
read : Bytes.Decode.Decoder a -> MVar a -> Task IOError a
read decoder (MVar id) =
    Eco.Kernel.MVar.read id
        |> Task.mapError IOErr.ofKernelTuple


{-| Takes the value out of an MVar, which lets a waiting `put` fill it again.
Waits while the MVar is empty. Fails when there is no such MVar. The decoder is
not used.
-}
take : Bytes.Decode.Decoder a -> MVar a -> Task IOError a
take decoder (MVar id) =
    Eco.Kernel.MVar.take id
        |> Task.mapError IOErr.ofKernelTuple


{-| Puts `value` into an MVar. Waits while the MVar is full. A waiting `take` may
receive the value at once, which leaves the MVar empty. Fails when there is no
such MVar. The encoder is not used.
-}
put : (a -> Bytes.Encode.Encoder) -> MVar a -> a -> Task IOError ()
put encoder (MVar id) value =
    Eco.Kernel.MVar.put id value
        |> Task.mapError IOErr.ofKernelTuple


{-| Removes an MVar, together with any value it holds. Dropping an MVar that does
not exist is not an error.

Use it only when nothing will use the MVar again. A later `read`, `take` or `put`
of it fails, and one that is already waiting never completes.

-}
drop : MVar a -> Task x ()
drop (MVar id) =
    Eco.Kernel.MVar.drop id
