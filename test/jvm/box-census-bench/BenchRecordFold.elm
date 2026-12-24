module BenchRecordFold exposing (main)

{-| A small benchmark for `jvm-box-census-programs.sh`, which counts the boxed numbers a program
allocates on the JVM. Its records have two `Int` and two `Float` fields. Each round maps a list of
1,000,000 of them to a new list, building one record and reading four fields per element, and folds
that list into an accumulator record of the same type. The records escape into list cells and
through the fold's closure, which is meant to keep the JVM's escape analysis from removing them.
-}

import Html exposing (text)


{-| The record under test, with number fields of two types.
-}
type alias Particle =
    { x : Int, y : Int, vx : Float, vy : Float }


{-| The number of records in the list.
-}
size : Int
size =
    1000000


{-| The number of turns `loop` takes.
-}
rounds : Int
rounds =
    60


{-| The list that the first round maps.
-}
initial : List Particle
initial =
    List.map (\i -> { x = i, y = i * 2, vx = toFloat i * 0.5, vy = 1.0 / toFloat i }) (List.range 1 size)


{-| Returns the next state of one record in round `r`, computed from all four fields.
-}
step : Int -> Particle -> Particle
step r p =
    { x = modBy 1000003 (p.x + r)
    , y = modBy 999983 (p.y + p.x)
    , vx = p.vx * 0.999 + 1.0
    , vy = p.vy * 0.5 + p.vx
    }


{-| Adds one record to the accumulator, field by field: the `Int` fields modulo a prime, and the
`Float` fields scaled down.
-}
combine : Particle -> Particle -> Particle
combine p acc =
    { x = modBy 1000000007 (acc.x + p.x)
    , y = modBy 1000000007 (acc.y + p.y)
    , vx = acc.vx + p.vx * 0.000001
    , vy = acc.vy + p.vy * 0.000001
    }


{-| Runs the rounds from `r` on, each mapping the list and folding the result into `acc`.
-}
loop : Int -> List Particle -> Particle -> Particle
loop r ps acc =
    if r >= rounds then
        acc

    else
        let
            next =
                List.map (step r) ps
        in
        loop (r + 1) next (List.foldl combine acc next)


main =
    let
        a =
            loop 0 initial { x = 0, y = 0, vx = 0, vy = 0 }

        _ =
            Debug.log "result" ( a.x + a.y, round (a.vx + a.vy) )
    in
    text "done"
