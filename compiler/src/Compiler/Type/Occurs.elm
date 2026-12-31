module Compiler.Type.Occurs exposing (occurs, isInfinite)

{-| An infinite type is one that contains itself, such as a variable `a` that
has been solved to `List a`. Such a type cannot be written down. This module
provides a test for whether a variable's solved type is infinite.

The solved types live in the union-find store of `Compiler.Type.UnionFind`, as
variables whose contents may refer to further variables. A cycle among those
references is an infinite type. `occurs` walks the references from one variable
and reports whether it ever reaches a variable a second time along the same
path.

The check is a separate walk over the store; nothing in this module runs it
automatically. It takes time in proportion to the size of the type in the store,
where a part that several others share counts once.


# Occurs Check

@docs occurs, isInfinite

-}

import Compiler.IR.Typed.TypeVars as Vars
import Compiler.Type.State.IO as IO exposing (IO)
import Compiler.Type.UnionFind as UF
import Dict exposing (Dict)
import Maybe.Extra as Maybe



-- ====== OCCURS ======


{-| Returns `True` when the type reachable from `var` contains a cycle, that is,
when some variable is reached again while following references from `var`.

Substructure shared between two branches is not a cycle. For an alias, only the
alias's arguments are followed, not the type it stands for. A lambda set is not
followed into: its members are not type structure, so no infinite type can arise
through them.

-}
occurs : Vars.Variable -> IO Bool
occurs var s =
    let
        left : Int
        left =
            occursHelp s [] var plainSteps
    in
    ( s, left == cycleFound || (left == stepsUsedUp && isInfinite var s) )


{-| The number of variables that `occurs` visits in the plain way, which is the
fastest one for small types. A variable that is shared is then visited once for
each path to it, and there can be endlessly many paths for a large type.
-}
plainSteps : Int
plainSteps =
    1000


{-| What `occursHelp` returns when it has met a cycle.
-}
cycleFound : Int
cycleFound =
    -1


{-| What `occursHelp` returns when it has made all its steps.
-}
stepsUsedUp : Int
stepsUsedUp =
    0


{-| Returns `cycleFound` when a variable on the path `seen` is reached again from
`var`, and otherwise what is left of `steps` after one for each variable
visited. It does nothing when `steps` is one of the two final results already.
-}
occursHelp : IO.State -> List Vars.Variable -> Vars.Variable -> Int -> Int
occursHelp s seen var steps =
    if steps <= stepsUsedUp then
        steps

    else if List.member var seen then
        cycleFound

    else
        case partsOf (Tuple.first (UF.getS s var)).content of
            [] ->
                steps - 1

            parts ->
                occursParts s (var :: seen) parts (steps - 1)


{-| Runs `occursHelp` on each of `parts`, one after the other.
-}
occursParts : IO.State -> List Vars.Variable -> List Vars.Variable -> Int -> Int
occursParts s seen parts steps =
    case parts of
        [] ->
            steps

        part :: rest ->
            occursParts s seen rest (occursHelp s seen part steps)


{-| Returns the variables that `content` is made of. A lambda set has none, and
an alias has its arguments.
-}
partsOf : Vars.Content -> List Vars.Variable
partsOf content =
    case content of
        Vars.Structure term ->
            case term of
                Vars.App1 _ _ args ->
                    args

                Vars.Fun1 a b ->
                    [ a, b ]

                Vars.FunL a b _ ->
                    [ a, b ]

                Vars.LambdaSet1 _ ->
                    -- Inclusion edges between lambda sets are not type
                    -- structure, so no infinite type arises through them.
                    []

                Vars.EmptyRecord1 ->
                    []

                Vars.Record1 fields ext ->
                    ext :: Dict.values fields

                Vars.Unit1 ->
                    []

                Vars.Tuple1 a b cs ->
                    a :: b :: Maybe.toList cs

        Vars.Alias _ _ args _ ->
            List.map Tuple.second args

        _ ->
            []


{-| Returns what `occurs` does, whatever the size and depth of the type: it
visits each class of variables once and does not use the stack.
-}
isInfinite : Vars.Variable -> IO.State -> Bool
isInfinite var s =
    walk s [ Enter var ] Dict.empty


{-| What `walk` has to do next: visit a variable, or note that all that the class
with this key is made of has been visited.
-}
type Task
    = Enter Vars.Variable
    | Leave Int


{-| Returns `True` when a class is reached again before it has been left.
`classes` has each class visited, by the key of its root, with `True` until it
has been left.
-}
walk : IO.State -> List Task -> Dict Int Bool -> Bool
walk s tasks classes =
    case tasks of
        [] ->
            False

        (Leave key) :: rest ->
            walk s rest (Dict.insert key False classes)

        (Enter var) :: rest ->
            let
                key : Int
                key =
                    IO.pointKey (Tuple.second (UF.repr var s))
            in
            case Dict.get key classes of
                Just True ->
                    True

                Just False ->
                    walk s rest classes

                Nothing ->
                    case partsOf (Tuple.first (UF.getS s var)).content of
                        [] ->
                            walk s rest (Dict.insert key False classes)

                        parts ->
                            walk s
                                (List.foldl (\part acc -> Enter part :: acc) (Leave key :: rest) parts)
                                (Dict.insert key True classes)
