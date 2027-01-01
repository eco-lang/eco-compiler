module Data.Graph.Cycles exposing (cycles)

{-| Which nodes of a graph are in a cycle: in a strongly connected component of more than one node, or with an edge to themselves.

It is one walk with two stacks (the path-based algorithm of Gabow) and needs no transposed graph. A node costs one `Array.set` and one
`BitSet.insert`, an edge one `Array.get` and one `BitSet.member`.

@docs cycles

-}

import Array exposing (Array)
import Data.BitSet as BitSet exposing (BitSet)


{-| A node on the path of the walk: the node, the number it was entered with, and the targets of it that are still to look at.
-}
type Frame
    = Frame Int Int (List Int)


type alias State =
    { pre : Array Int
    , done : BitSet
    , found : BitSet
    , counter : Int
    }


{-| Returns the nodes that are in a cycle. `targets` has what each node leads to; a target outside the array is no node and does not count.
-}
cycles : Array (List Int) -> BitSet
cycles targets =
    let
        size : Int
        size =
            Array.length targets
    in
    scan targets size 0 { pre = Array.repeat size -1, done = BitSet.emptyWithSize size, found = BitSet.emptyWithSize size, counter = 0 }


scan : Array (List Int) -> Int -> Int -> State -> BitSet
scan targets size id state =
    if id >= size then
        state.found

    else if Maybe.withDefault 0 (Array.get id state.pre) >= 0 then
        scan targets size (id + 1) state

    else
        let
            own : List Int
            own =
                Maybe.withDefault [] (Array.get id targets)
        in
        if List.isEmpty own then
            -- A node that leads nowhere is a component of its own. It gets no number, and whoever leads to it finds again that it leads nowhere.
            scan targets size (id + 1) state

        else
            scan targets
                size
                (id + 1)
                (walk targets
                    id
                    state.counter
                    own
                    []
                    (Array.set id state.counter state.pre)
                    state.done
                    (selfLoop id own state.found)
                    (state.counter + 1)
                    [ id ]
                    [ state.counter ]
                )


selfLoop : Int -> List Int -> BitSet -> BitSet
selfLoop id own found =
    if List.member id own then
        BitSet.insert id found

    else
        found


{-| At node `v`, entered with number `pv`, with `rest` of its targets to look at. `frames` are the nodes before it on the path; `open` has the nodes
that have a number and no component yet, the last one first; `bounds` has the numbers at which the components that may still grow start. It is one
function that calls only itself, so the walk is a loop however deep the graph is.
-}
walk : Array (List Int) -> Int -> Int -> List Int -> List Frame -> Array Int -> BitSet -> BitSet -> Int -> List Int -> List Int -> State
walk targets v pv rest frames pre done found counter open bounds =
    case rest of
        w :: more ->
            case Array.get w pre of
                Just pw ->
                    if pw < 0 then
                        let
                            own : List Int
                            own =
                                Maybe.withDefault [] (Array.get w targets)
                        in
                        if List.isEmpty own then
                            walk targets v pv more frames pre done found counter open bounds

                        else
                            walk targets w counter own (Frame v pv more :: frames) (Array.set w counter pre) done (selfLoop w own found) (counter + 1) (w :: open) (counter :: bounds)

                    else if BitSet.member w done then
                        walk targets v pv more frames pre done found counter open bounds

                    else
                        walk targets v pv more frames pre done found counter open (above pw bounds)

                Nothing ->
                    walk targets v pv more frames pre done found counter open bounds

        [] ->
            let
                closed : Closed
                closed =
                    finish v pv done found open bounds
            in
            case frames of
                (Frame u pu more) :: outer ->
                    walk targets u pu more outer pre closed.done closed.found counter closed.open closed.bounds

                [] ->
                    { pre = pre, done = closed.done, found = closed.found, counter = counter }


type alias Closed =
    { open : List Int
    , done : BitSet
    , found : BitSet
    , bounds : List Int
    }


{-| Node `v` has no target left. If a component starts at it, the nodes after it in `open` and itself are that component.
-}
finish : Int -> Int -> BitSet -> BitSet -> List Int -> List Int -> Closed
finish v pv done found open bounds =
    case bounds of
        top :: lower ->
            if top == pv then
                case open of
                    first :: others ->
                        if first == v then
                            { open = others, done = BitSet.insert v done, found = found, bounds = lower }

                        else
                            close v open done found lower

                    [] ->
                        { open = open, done = done, found = found, bounds = lower }

            else
                { open = open, done = done, found = found, bounds = bounds }

        [] ->
            { open = open, done = done, found = found, bounds = bounds }


close : Int -> List Int -> BitSet -> BitSet -> List Int -> Closed
close v open done found bounds =
    case open of
        x :: rest ->
            if x == v then
                { open = rest, done = BitSet.insert x done, found = BitSet.insert x found, bounds = bounds }

            else
                close v rest (BitSet.insert x done) (BitSet.insert x found) bounds

        [] ->
            { open = [], done = done, found = found, bounds = bounds }


above : Int -> List Int -> List Int
above pw bounds =
    case bounds of
        top :: lower ->
            if top > pw then
                above pw lower

            else
                bounds

        [] ->
            bounds
