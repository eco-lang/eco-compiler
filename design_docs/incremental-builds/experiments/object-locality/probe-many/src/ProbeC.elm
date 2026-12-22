module ProbeC exposing (run)

import Dynamic


type alias Rc0 =
    { cf0a : Int, cf0b : String, cf0c : List Int }


type Cc1
    = Cc1x Int
    | Cc1y String (Maybe Int)
    | Cc1z


type alias Rc2 =
    { cf2a : Int, cf2b : String }


type Cc3
    = Cc3x Int
    | Cc3y String (Maybe Int)
    | Cc3z


type alias Rc4 =
    { cf4a : Int, cf4b : String, cf4c : List Int }


type Cc5
    = Cc5x Int
    | Cc5y String (Maybe Int)
    | Cc5z


type alias Rc6 =
    { cf6a : Int, cf6b : String }


type Cc7
    = Cc7x Int
    | Cc7y String (Maybe Int)
    | Cc7z


type alias Rc8 =
    { cf8a : Int, cf8b : String, cf8c : List Int }


type Cc9
    = Cc9x Int
    | Cc9y String (Maybe Int)
    | Cc9z


type alias Rc10 =
    { cf10a : Int, cf10b : String }


type Cc11
    = Cc11x Int
    | Cc11y String (Maybe Int)
    | Cc11z


type alias Rc12 =
    { cf12a : Int, cf12b : String, cf12c : List Int }


type Cc13
    = Cc13x Int
    | Cc13y String (Maybe Int)
    | Cc13z


type alias Rc14 =
    { cf14a : Int, cf14b : String }


type Cc15
    = Cc15x Int
    | Cc15y String (Maybe Int)
    | Cc15z


fc0 : Int -> String
fc0 n =
    let
        v = { cf0a = n, cf0b = "v0", cf0c = [ n, 0 ] }

        xs = List.map (\x -> x * n + 0) [ 1, 2, 3 ]

        _ = Debug.log "ProbeC.fc0" v

    in
    "ProbeC.fc0:" ++ Debug.toString v ++ Debug.toString xs


fc1 : Int -> String
fc1 n =
    let
        v = (if modBy 2 n == 0 then Cc1x n else Cc1y "w1" (Just n))

        xs = [ n ]

        back = (Dynamic.to (Dynamic.from v) == Ok v)

    in
    "ProbeC.fc1:" ++ Debug.toString v ++ Debug.toString xs ++ (if back then "+" else "-")


fc2 : Int -> String
fc2 n =
    let
        v = { cf2a = n, cf2b = "v2" }

        xs = [ n ]

    in
    "ProbeC.fc2:" ++ Debug.toString v ++ Debug.toString xs


fc3 : Int -> String
fc3 n =
    let
        v = (if modBy 2 n == 0 then Cc3x n else Cc3y "w3" (Just n))

        xs = List.map (\x -> x * n + 3) [ 1, 2, 3 ]

    in
    "ProbeC.fc3:" ++ Debug.toString v ++ Debug.toString xs


fc4 : Int -> String
fc4 n =
    let
        v = { cf4a = n, cf4b = "v4", cf4c = [ n, 4 ] }

        xs = [ n ]

    in
    "ProbeC.fc4:" ++ Debug.toString v ++ Debug.toString xs


fc5 : Int -> String
fc5 n =
    let
        v = (if modBy 2 n == 0 then Cc5x n else Cc5y "w5" (Just n))

        xs = [ n ]

        _ = Debug.log "ProbeC.fc5" v

        back = (Dynamic.to (Dynamic.from v) == Ok v)

    in
    "ProbeC.fc5:" ++ Debug.toString v ++ Debug.toString xs ++ (if back then "+" else "-")


fc6 : Int -> String
fc6 n =
    let
        v = { cf6a = n, cf6b = "v6" }

        xs = List.map (\x -> x * n + 6) [ 1, 2, 3 ]

    in
    "ProbeC.fc6:" ++ Debug.toString v ++ Debug.toString xs


fc7 : Int -> String
fc7 n =
    let
        v = (if modBy 2 n == 0 then Cc7x n else Cc7y "w7" (Just n))

        xs = [ n ]

    in
    "ProbeC.fc7:" ++ Debug.toString v ++ Debug.toString xs


fc8 : Int -> String
fc8 n =
    let
        v = { cf8a = n, cf8b = "v8", cf8c = [ n, 8 ] }

        xs = [ n ]

    in
    "ProbeC.fc8:" ++ Debug.toString v ++ Debug.toString xs


fc9 : Int -> String
fc9 n =
    let
        v = (if modBy 2 n == 0 then Cc9x n else Cc9y "w9" (Just n))

        xs = List.map (\x -> x * n + 9) [ 1, 2, 3 ]

        back = (Dynamic.to (Dynamic.from v) == Ok v)

    in
    "ProbeC.fc9:" ++ Debug.toString v ++ Debug.toString xs ++ (if back then "+" else "-")


fc10 : Int -> String
fc10 n =
    let
        v = { cf10a = n, cf10b = "v10" }

        xs = [ n ]

        _ = Debug.log "ProbeC.fc10" v

    in
    "ProbeC.fc10:" ++ Debug.toString v ++ Debug.toString xs


fc11 : Int -> String
fc11 n =
    let
        v = (if modBy 2 n == 0 then Cc11x n else Cc11y "w11" (Just n))

        xs = [ n ]

    in
    "ProbeC.fc11:" ++ Debug.toString v ++ Debug.toString xs


fc12 : Int -> String
fc12 n =
    let
        v = { cf12a = n, cf12b = "v12", cf12c = [ n, 12 ] }

        xs = List.map (\x -> x * n + 12) [ 1, 2, 3 ]

    in
    "ProbeC.fc12:" ++ Debug.toString v ++ Debug.toString xs


fc13 : Int -> String
fc13 n =
    let
        v = (if modBy 2 n == 0 then Cc13x n else Cc13y "w13" (Just n))

        xs = [ n ]

        back = (Dynamic.to (Dynamic.from v) == Ok v)

    in
    "ProbeC.fc13:" ++ Debug.toString v ++ Debug.toString xs ++ (if back then "+" else "-")


fc14 : Int -> String
fc14 n =
    let
        v = { cf14a = n, cf14b = "v14" }

        xs = [ n ]

    in
    "ProbeC.fc14:" ++ Debug.toString v ++ Debug.toString xs


fc15 : Int -> String
fc15 n =
    let
        v = (if modBy 2 n == 0 then Cc15x n else Cc15y "w15" (Just n))

        xs = List.map (\x -> x * n + 15) [ 1, 2, 3 ]

        _ = Debug.log "ProbeC.fc15" v

    in
    "ProbeC.fc15:" ++ Debug.toString v ++ Debug.toString xs


run : Int -> List String
run n =
    [ fc0 n
    , fc1 n
    , fc2 n
    , fc3 n
    , fc4 n
    , fc5 n
    , fc6 n
    , fc7 n
    , fc8 n
    , fc9 n
    , fc10 n
    , fc11 n
    , fc12 n
    , fc13 n
    , fc14 n
    , fc15 n
    ]
