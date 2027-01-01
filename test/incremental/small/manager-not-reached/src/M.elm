effect module M where { command = MyCmd } exposing (colour, note, plus, twice)

import Platform
import Task exposing (Task)


type MyCmd msg
    = Note Int


type Colour
    = Red
    | Blue


colour : Colour
colour =
    Blue


plus : Int -> Int -> Int
plus =
    Elm.Kernel.Basics.add


twice : Int -> Int
twice n =
    plus n n


cmdMap : (a -> b) -> MyCmd a -> MyCmd b
cmdMap _ (Note n) =
    Note n


note : Int -> Cmd msg
note n =
    command (Note n)


init : Task Never ()
init =
    Task.succeed ()


onEffects : Platform.Router msg () -> List (MyCmd msg) -> () -> Task Never ()
onEffects _ _ state =
    Task.succeed state


onSelfMsg : Platform.Router msg () -> () -> () -> Task Never ()
onSelfMsg _ _ state =
    Task.succeed state
