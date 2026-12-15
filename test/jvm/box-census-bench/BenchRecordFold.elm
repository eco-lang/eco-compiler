module BenchRecordFold exposing (main)

{-| RA-shapes micro-benchmark 1: records of two Ints and two Floats. Each round maps a list of
1,000,000 such records to a new list (one record built and four fields read per element) and
folds it into an accumulator record of the same type. The records escape into list cells and
through the fold's closure, so the JVM's escape analysis cannot remove them.
-}

import Html exposing (text)


type alias Particle =
    { x : Int, y : Int, vx : Float, vy : Float }


size : Int
size =
    1000000


rounds : Int
rounds =
    60


initial : List Particle
initial =
    List.map (\i -> { x = i, y = i * 2, vx = toFloat i * 0.5, vy = 1.0 / toFloat i }) (List.range 1 size)


step : Int -> Particle -> Particle
step r p =
    { x = modBy 1000003 (p.x + r)
    , y = modBy 999983 (p.y + p.x)
    , vx = p.vx * 0.999 + 1.0
    , vy = p.vy * 0.5 + p.vx
    }


combine : Particle -> Particle -> Particle
combine p acc =
    { x = modBy 1000000007 (acc.x + p.x)
    , y = modBy 1000000007 (acc.y + p.y)
    , vx = acc.vx + p.vx * 0.000001
    , vy = acc.vy + p.vy * 0.000001
    }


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
