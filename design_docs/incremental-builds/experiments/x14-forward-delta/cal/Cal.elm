module Cal exposing (main)

{-| What the bookkeeping engine's basic operations cost in Elm compiled by Eco, on the engine's own store file.
-}

import Array exposing (Array)
import Bitwise
import Bytes exposing (Bytes)
import Bytes.Decode as D
import Bytes.Encode as E
import Data.BitSet as BitSet exposing (BitSet)
import Data.Graph as Graph
import Dict exposing (Dict)
import FileSystem
import FileSystem.Handle as Handle
import Path
import Stream
import System
import Task exposing (Task)
import Time


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram run


u32 : D.Decoder Int
u32 =
    D.unsignedInt32 Bytes.LE


u64 : D.Decoder Int
u64 =
    D.map2 (\lo hi -> lo + hi * 4294967296) u32 u32


listOf : Int -> D.Decoder a -> D.Decoder (List a)
listOf n d =
    D.loop ( n, [] )
        (\( k, acc ) ->
            if k <= 0 then
                D.succeed (D.Done (List.reverse acc))

            else
                D.map (\x -> D.Loop ( k - 1, x :: acc )) d
        )


arrayOf : Int -> D.Decoder a -> D.Decoder (Array a)
arrayOf n d =
    D.map Array.fromList (listOf n d)


type alias Graph =
    { names : Array Int, attr : Array Int, off : Array Int, adj : Array Int, off1 : Array Int, adj1 : Array Int, off2 : Array Int, adj2 : Array Int }


edges : Int -> D.Decoder ( Array Int, Array Int )
edges n =
    arrayOf (n + 1) u32
        |> D.andThen (\off -> D.map (\adj -> ( off, adj )) (arrayOf (Maybe.withDefault 0 (Array.get n off)) u32))


graph : Int -> D.Decoder Graph
graph n =
    D.map5 (\a b ( c, d ) ( e, f ) ( g, h ) -> Graph a b c d e f g h) (arrayOf n u64) (arrayOf n u32) (edges n) (edges n) (edges n)


mark : Array Int -> Array Int -> List Int -> BitSet -> Int -> ( BitSet, Int )
mark off adj stack seen count =
    case stack of
        [] ->
            ( seen, count )

        i :: rest ->
            let
                from =
                    Maybe.withDefault 0 (Array.get i off)

                to =
                    Maybe.withDefault 0 (Array.get (i + 1) off)

                ( stack1, seen1, count1 ) =
                    push adj from to rest seen count
            in
            mark off adj stack1 seen1 count1


push : Array Int -> Int -> Int -> List Int -> BitSet -> Int -> ( List Int, BitSet, Int )
push adj k to stack seen count =
    if k >= to then
        ( stack, seen, count )

    else
        let
            j =
                Maybe.withDefault 0 (Array.get k adj)
        in
        if BitSet.member j seen then
            push adj (k + 1) to stack seen count

        else
            push adj (k + 1) to (j :: stack) (BitSet.insert j seen) (count + 1)


type alias Rec =
    { head : List Int, lists : List (List Int) }


rec : D.Decoder Rec
rec =
    D.map2 Rec (listOf 12 u64) (listOf 14 (u64 |> D.andThen (\n -> listOf n u64)))


shard : D.Decoder ( Int, Int )
shard =
    u64
        |> D.andThen
            (\n ->
                D.map
                    (\rs -> ( n, List.foldl (\r a -> List.foldl (\l b -> List.length l + b) a r.lists) 0 rs ))
                    (listOf n rec)
            )


entry : D.Decoder Int
entry =
    D.map4 (\f _ _ r -> f + r) u64 u64 u64 u64


{-| The compiler's own algorithm, on the reference graph: how many nodes are in a call cycle.
-}
cycles : Int -> Array Int -> Array Int -> Int
cycles n off adj =
    let
        out i =
            targets adj (get i off) (get (i + 1) off) []

        fwd =
            Array.initialize n out

        ( _, trans, loops ) =
            Array.foldl
                (\js ( i, t, l ) ->
                    ( i + 1
                    , List.foldl (\j t1 -> Array.set j (i :: Maybe.withDefault [] (Array.get j t1)) t1) t js
                    , if List.member i js then
                        BitSet.insert i l

                      else
                        l
                    )
                )
                ( 0, Array.repeat n [], BitSet.fromSize n )
                fwd
    in
    Graph.stronglyConnCompInt { fwd = fwd, trans = trans, selfLoops = loops, size = n }
        |> List.foldl
            (\c k ->
                case c of
                    Graph.AcyclicSCC _ ->
                        k

                    Graph.CyclicSCC _ xs ->
                        k + 1 + List.length xs
            )
            0


targets : Array Int -> Int -> Int -> List Int -> List Int
targets adj k to acc =
    if k >= to then
        acc

    else
        targets adj (k + 1) to (get k adj :: acc)


encodeInts : List Int -> Bytes
encodeInts xs =
    E.encode (E.sequence (List.concatMap (\x -> [ E.unsignedInt32 Bytes.LE x, E.unsignedInt32 Bytes.LE (x // 65536) ]) xs))


timed : System.Environment -> String -> Task FileSystem.Error a -> (a -> String) -> Task FileSystem.Error a
timed env label task show =
    Time.now
        |> Task.andThen
            (\t0 ->
                task
                    |> Task.andThen
                        (\a ->
                            let
                                s =
                                    show a
                            in
                            Time.now
                                |> Task.andThen
                                    (\t1 -> Stream.logLine (label ++ ": " ++ String.fromInt (Time.posixToMillis t1 - Time.posixToMillis t0) ++ " ms  " ++ s) env.stdout |> Task.map (\_ -> a) |> Task.onError (\_ -> Task.succeed a))
                        )
            )


get : Int -> Array Int -> Int
get i a =
    Maybe.withDefault 0 (Array.get i a)


force : D.Decoder a -> Bytes -> Task FileSystem.Error (Maybe a)
force d b =
    Task.succeed () |> Task.map (\_ -> D.decode d b)


readUnits : Handle.Handle Handle.ReadAccess Never -> Array Int -> List Int -> ( Int, Int, Int ) -> Task FileSystem.Error ( Int, Int, Int )
readUnits h dir us (( a, b, c ) as acc) =
    case us of
        [] ->
            Task.succeed acc

        u :: rest ->
            Handle.readFromOffset h { offset = get (2 * u) dir, length = get (2 * u + 1) dir }
                |> Task.andThen
                    (\bytes ->
                        case D.decode shard bytes of
                            Just ( n, m ) ->
                                readUnits h dir rest ( a + n, b + m, c + Bytes.width bytes )

                            Nothing ->
                                readUnits h dir rest ( -1000000, b, c )
                    )


readPages : Handle.Handle Handle.ReadAccess Never -> Int -> Int -> Int -> Int -> Task FileSystem.Error Int
readPages h base npage k acc =
    if k <= 0 then
        Task.succeed acc

    else
        Handle.readFromOffset h { offset = base + 4096 * modBy npage (k * 7919), length = 4096 }
            |> Task.andThen (\b -> readPages h base npage (k - 1) (acc + List.sum (Maybe.withDefault [] (D.decode (listOf 128 entry) b))))


run : System.Environment -> Task Never ()
run env =
    let
        path =
            env.args |> List.drop 1 |> List.head |> Maybe.withDefault "store"
    in
    Handle.openForRead (Path.fromPosixString path)
        |> Task.andThen
            (\h ->
                Handle.readFromOffset h { offset = 0, length = 128 }
                    |> Task.andThen
                        (\hb ->
                            let
                                head =
                                    Maybe.withDefault Array.empty (D.decode (arrayOf 16 u64) hb)

                                n =
                                    get 1 head

                                nunit =
                                    get 2 head
                            in
                            timed env "graph pread" (Handle.readFromOffset h { offset = get 4 head, length = get 5 head }) (\b -> String.fromInt (Bytes.width b) ++ " bytes")
                                |> Task.andThen (\gb -> timed env "graph decode" (force (graph n) gb) (\g -> Maybe.withDefault "FAILED" (Maybe.map (\x -> String.fromInt (Array.length x.adj + Array.length x.adj1 + Array.length x.adj2) ++ " edges") g)))
                                |> Task.andThen
                                    (\mg ->
                                        case mg of
                                            Nothing ->
                                                Task.succeed ()

                                            Just g ->
                                                timed env "names to Dict" (Task.succeed () |> Task.map (\_ -> Tuple.second (Array.foldl (\x ( i, d ) -> ( i + 1, Dict.insert x i d )) ( 0, Dict.empty ) g.names))) (\d -> String.fromInt (Dict.size d))
                                                    |> Task.andThen (\_ -> timed env "mark 1" (Task.succeed () |> Task.map (\_ -> mark g.off g.adj [ 0 ] (BitSet.insert 0 (BitSet.fromSize n)) 1)) (\( _, c ) -> String.fromInt c ++ " live"))
                                                    |> Task.andThen (\_ -> timed env "mark 2" (Task.succeed () |> Task.map (\_ -> mark g.off1 g.adj1 [ 0 ] (BitSet.insert 0 (BitSet.fromSize n)) 1)) (\( _, c ) -> String.fromInt c ++ " live"))
                                                    |> Task.andThen (\_ -> timed env "call cycles" (Task.succeed () |> Task.map (\_ -> cycles n g.off g.adj)) (\c -> String.fromInt c ++ " in cycles"))
                                                    |> Task.andThen (\_ -> let xs = List.range 1 125000 in timed env "encode 1 MB" (Task.succeed () |> Task.map (\_ -> encodeInts xs)) (\b -> String.fromInt (Bytes.width b) ++ " bytes"))
                                                    |> Task.map (\_ -> ())
                                    )
                                |> Task.andThen (\_ -> Handle.readFromOffset h { offset = get 6 head, length = get 7 head })
                                |> Task.andThen (\db -> timed env "unit directory" (force (arrayOf (2 * nunit) u64) db) (\_ -> ""))
                                |> Task.andThen
                                    (\md ->
                                        let
                                            dir =
                                                Maybe.withDefault Array.empty md

                                            show ( a, b, c ) =
                                                String.fromInt a ++ " specs, " ++ String.fromInt b ++ " items, " ++ String.fromInt c ++ " bytes"
                                        in
                                        timed env "100 index pages" (readPages h (get 8 head) (get 3 head) 100 0) (\_ -> "")
                                            |> Task.andThen (\_ -> timed env "1000 index pages" (readPages h (get 8 head) (get 3 head) 1000 0) (\_ -> ""))
                                            |> Task.andThen (\_ -> timed env "10 unit shards" (readUnits h dir (List.map (\k -> k * 50) (List.range 1 10)) ( 0, 0, 0 )) show)
                                            |> Task.andThen (\_ -> timed env "100 unit shards" (readUnits h dir (List.map (\k -> k * 5) (List.range 1 100)) ( 0, 0, 0 )) show)
                                            |> Task.andThen (\_ -> timed env "all unit shards" (readUnits h dir (List.range 0 (nunit - 1)) ( 0, 0, 0 )) show)
                                    )
                        )
            )
        |> Task.map (\_ -> ())
        |> Task.onError (\e -> Stream.logLine (FileSystem.errorToString e) env.stdout |> Task.onError (\_ -> Task.succeed ()) |> Task.map (\_ -> ()))
