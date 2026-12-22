module ProbeA exposing (run)

import Dynamic


type alias Ra0 =
    { af0a : Int, af0b : String, af0c : List Int }


type Ca1
    = Ca1x Int
    | Ca1y String (Maybe Int)
    | Ca1z


type alias Ra2 =
    { af2a : Int, af2b : String }


type Ca3
    = Ca3x Int
    | Ca3y String (Maybe Int)
    | Ca3z


type alias Ra4 =
    { af4a : Int, af4b : String, af4c : List Int }


type Ca5
    = Ca5x Int
    | Ca5y String (Maybe Int)
    | Ca5z


type alias Ra6 =
    { af6a : Int, af6b : String }


type Ca7
    = Ca7x Int
    | Ca7y String (Maybe Int)
    | Ca7z


type alias Ra8 =
    { af8a : Int, af8b : String, af8c : List Int }


type Ca9
    = Ca9x Int
    | Ca9y String (Maybe Int)
    | Ca9z


type alias Ra10 =
    { af10a : Int, af10b : String }


type Ca11
    = Ca11x Int
    | Ca11y String (Maybe Int)
    | Ca11z


type alias Ra12 =
    { af12a : Int, af12b : String, af12c : List Int }


type Ca13
    = Ca13x Int
    | Ca13y String (Maybe Int)
    | Ca13z


type alias Ra14 =
    { af14a : Int, af14b : String }


type Ca15
    = Ca15x Int
    | Ca15y String (Maybe Int)
    | Ca15z


fa0 : Int -> String
fa0 n =
    let
        v = { af0a = n, af0b = "v0", af0c = [ n, 0 ] }

        xs = List.map (\x -> x * n + 0) [ 1, 2, 3 ]

        _ = Debug.log "ProbeA.fa0" v

    in
    "ProbeA.fa0:" ++ Debug.toString v ++ Debug.toString xs


fa1 : Int -> String
fa1 n =
    let
        v = (if modBy 2 n == 0 then Ca1x n else Ca1y "w1" (Just n))

        xs = [ n ]

        back = (Dynamic.to (Dynamic.from v) == Ok v)

    in
    "ProbeA.fa1:" ++ Debug.toString v ++ Debug.toString xs ++ (if back then "+" else "-")


fa2 : Int -> String
fa2 n =
    let
        v = { af2a = n, af2b = "v2" }

        xs = [ n ]

    in
    "ProbeA.fa2:" ++ Debug.toString v ++ Debug.toString xs


fa3 : Int -> String
fa3 n =
    let
        v = (if modBy 2 n == 0 then Ca3x n else Ca3y "w3" (Just n))

        xs = List.map (\x -> x * n + 3) [ 1, 2, 3 ]

    in
    "ProbeA.fa3:" ++ Debug.toString v ++ Debug.toString xs


fa4 : Int -> String
fa4 n =
    let
        v = { af4a = n, af4b = "v4", af4c = [ n, 4 ] }

        xs = [ n ]

    in
    "ProbeA.fa4:" ++ Debug.toString v ++ Debug.toString xs


fa5 : Int -> String
fa5 n =
    let
        v = (if modBy 2 n == 0 then Ca5x n else Ca5y "w5" (Just n))

        xs = [ n ]

        _ = Debug.log "ProbeA.fa5" v

        back = (Dynamic.to (Dynamic.from v) == Ok v)

    in
    "ProbeA.fa5:" ++ Debug.toString v ++ Debug.toString xs ++ (if back then "+" else "-")


fa6 : Int -> String
fa6 n =
    let
        v = { af6a = n, af6b = "v6" }

        xs = List.map (\x -> x * n + 6) [ 1, 2, 3 ]

    in
    "ProbeA.fa6:" ++ Debug.toString v ++ Debug.toString xs


fa7 : Int -> String
fa7 n =
    let
        v = (if modBy 2 n == 0 then Ca7x n else Ca7y "w7" (Just n))

        xs = [ n ]

    in
    "ProbeA.fa7:" ++ Debug.toString v ++ Debug.toString xs


fa8 : Int -> String
fa8 n =
    let
        v = { af8a = n, af8b = "v8", af8c = [ n, 8 ] }

        xs = [ n ]

    in
    "ProbeA.fa8:" ++ Debug.toString v ++ Debug.toString xs


fa9 : Int -> String
fa9 n =
    let
        v = (if modBy 2 n == 0 then Ca9x n else Ca9y "w9" (Just n))

        xs = List.map (\x -> x * n + 9) [ 1, 2, 3 ]

        back = (Dynamic.to (Dynamic.from v) == Ok v)

    in
    "ProbeA.fa9:" ++ Debug.toString v ++ Debug.toString xs ++ (if back then "+" else "-")


fa10 : Int -> String
fa10 n =
    let
        v = { af10a = n, af10b = "v10" }

        xs = [ n ]

        _ = Debug.log "ProbeA.fa10" v

    in
    "ProbeA.fa10:" ++ Debug.toString v ++ Debug.toString xs


fa11 : Int -> String
fa11 n =
    let
        v = (if modBy 2 n == 0 then Ca11x n else Ca11y "w11" (Just n))

        xs = [ n ]

    in
    "ProbeA.fa11:" ++ Debug.toString v ++ Debug.toString xs


fa12 : Int -> String
fa12 n =
    let
        v = { af12a = n, af12b = "v12", af12c = [ n, 12 ] }

        xs = List.map (\x -> x * n + 12) [ 1, 2, 3 ]

    in
    "ProbeA.fa12:" ++ Debug.toString v ++ Debug.toString xs


fa13 : Int -> String
fa13 n =
    let
        v = (if modBy 2 n == 0 then Ca13x n else Ca13y "w13" (Just n))

        xs = [ n ]

        back = (Dynamic.to (Dynamic.from v) == Ok v)

    in
    "ProbeA.fa13:" ++ Debug.toString v ++ Debug.toString xs ++ (if back then "+" else "-")


fa14 : Int -> String
fa14 n =
    let
        v = { af14a = n, af14b = "v14" }

        xs = [ n ]

    in
    "ProbeA.fa14:" ++ Debug.toString v ++ Debug.toString xs


fa15 : Int -> String
fa15 n =
    let
        v = (if modBy 2 n == 0 then Ca15x n else Ca15y "w15" (Just n))

        xs = List.map (\x -> x * n + 15) [ 1, 2, 3 ]

        _ = Debug.log "ProbeA.fa15" v

    in
    "ProbeA.fa15:" ++ Debug.toString v ++ Debug.toString xs


run : Int -> List String
run n =
    [ fa0 n
    , fa1 n
    , fa2 n
    , fa3 n
    , fa4 n
    , fa5 n
    , fa6 n
    , fa7 n
    , fa8 n
    , fa9 n
    , fa10 n
    , fa11 n
    , fa12 n
    , fa13 n
    , fa14 n
    , fa15 n
    ]
