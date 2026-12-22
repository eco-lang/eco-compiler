module ProbeB exposing (run)

import Dynamic


type alias Rb0 =
    { bf0a : Int, bf0b : String, bf0c : List Int }


type Cb1
    = Cb1x Int
    | Cb1y String (Maybe Int)
    | Cb1z


type alias Rb2 =
    { bf2a : Int, bf2b : String }


type Cb3
    = Cb3x Int
    | Cb3y String (Maybe Int)
    | Cb3z


type alias Rb4 =
    { bf4a : Int, bf4b : String, bf4c : List Int }


type Cb5
    = Cb5x Int
    | Cb5y String (Maybe Int)
    | Cb5z


type alias Rb6 =
    { bf6a : Int, bf6b : String }


type Cb7
    = Cb7x Int
    | Cb7y String (Maybe Int)
    | Cb7z


type alias Rb8 =
    { bf8a : Int, bf8b : String, bf8c : List Int }


type Cb9
    = Cb9x Int
    | Cb9y String (Maybe Int)
    | Cb9z


type alias Rb10 =
    { bf10a : Int, bf10b : String }


type Cb11
    = Cb11x Int
    | Cb11y String (Maybe Int)
    | Cb11z


type alias Rb12 =
    { bf12a : Int, bf12b : String, bf12c : List Int }


type Cb13
    = Cb13x Int
    | Cb13y String (Maybe Int)
    | Cb13z


type alias Rb14 =
    { bf14a : Int, bf14b : String }


type Cb15
    = Cb15x Int
    | Cb15y String (Maybe Int)
    | Cb15z


fb0 : Int -> String
fb0 n =
    let
        v = { bf0a = n, bf0b = "v0", bf0c = [ n, 0 ] }

        xs = List.map (\x -> x * n + 0) [ 1, 2, 3 ]

        _ = Debug.log "ProbeB.fb0" v

    in
    "ProbeB.fb0:" ++ Debug.toString v ++ Debug.toString xs


fb1 : Int -> String
fb1 n =
    let
        v = (if modBy 2 n == 0 then Cb1x n else Cb1y "w1" (Just n))

        xs = [ n ]

        back = (Dynamic.to (Dynamic.from v) == Ok v)

    in
    "ProbeB.fb1:" ++ Debug.toString v ++ Debug.toString xs ++ (if back then "+" else "-")


fb2 : Int -> String
fb2 n =
    let
        v = { bf2a = n, bf2b = "v2" }

        xs = [ n ]

    in
    "ProbeB.fb2:" ++ Debug.toString v ++ Debug.toString xs


fb3 : Int -> String
fb3 n =
    let
        v = (if modBy 2 n == 0 then Cb3x n else Cb3y "w3" (Just n))

        xs = List.map (\x -> x * n + 3) [ 1, 2, 3 ]

    in
    "ProbeB.fb3:" ++ Debug.toString v ++ Debug.toString xs


fb4 : Int -> String
fb4 n =
    let
        v = { bf4a = n, bf4b = "v4", bf4c = [ n, 4 ] }

        xs = [ n ]

    in
    "ProbeB.fb4:" ++ Debug.toString v ++ Debug.toString xs


fb5 : Int -> String
fb5 n =
    let
        v = (if modBy 2 n == 0 then Cb5x n else Cb5y "w5" (Just n))

        xs = [ n ]

        _ = Debug.log "ProbeB.fb5" v

        back = (Dynamic.to (Dynamic.from v) == Ok v)

    in
    "ProbeB.fb5:" ++ Debug.toString v ++ Debug.toString xs ++ (if back then "+" else "-")


fb6 : Int -> String
fb6 n =
    let
        v = { bf6a = n, bf6b = "v6" }

        xs = List.map (\x -> x * n + 6) [ 1, 2, 3 ]

    in
    "ProbeB.fb6:" ++ Debug.toString v ++ Debug.toString xs


fb7 : Int -> String
fb7 n =
    let
        v = (if modBy 2 n == 0 then Cb7x n else Cb7y "w7" (Just n))

        xs = [ n ]

    in
    "ProbeB.fb7:" ++ Debug.toString v ++ Debug.toString xs


fb8 : Int -> String
fb8 n =
    let
        v = { bf8a = n, bf8b = "v8", bf8c = [ n, 8 ] }

        xs = [ n ]

    in
    "ProbeB.fb8:" ++ Debug.toString v ++ Debug.toString xs


fb9 : Int -> String
fb9 n =
    let
        v = (if modBy 2 n == 0 then Cb9x n else Cb9y "w9" (Just n))

        xs = List.map (\x -> x * n + 9) [ 1, 2, 3 ]

        back = (Dynamic.to (Dynamic.from v) == Ok v)

    in
    "ProbeB.fb9:" ++ Debug.toString v ++ Debug.toString xs ++ (if back then "+" else "-")


fb10 : Int -> String
fb10 n =
    let
        v = { bf10a = n, bf10b = "v10" }

        xs = [ n ]

        _ = Debug.log "ProbeB.fb10" v

    in
    "ProbeB.fb10:" ++ Debug.toString v ++ Debug.toString xs


fb11 : Int -> String
fb11 n =
    let
        v = (if modBy 2 n == 0 then Cb11x n else Cb11y "w11" (Just n))

        xs = [ n ]

    in
    "ProbeB.fb11:" ++ Debug.toString v ++ Debug.toString xs


fb12 : Int -> String
fb12 n =
    let
        v = { bf12a = n, bf12b = "v12", bf12c = [ n, 12 ] }

        xs = List.map (\x -> x * n + 12) [ 1, 2, 3 ]

    in
    "ProbeB.fb12:" ++ Debug.toString v ++ Debug.toString xs


fb13 : Int -> String
fb13 n =
    let
        v = (if modBy 2 n == 0 then Cb13x n else Cb13y "w13" (Just n))

        xs = [ n ]

        back = (Dynamic.to (Dynamic.from v) == Ok v)

    in
    "ProbeB.fb13:" ++ Debug.toString v ++ Debug.toString xs ++ (if back then "+" else "-")


fb14 : Int -> String
fb14 n =
    let
        v = { bf14a = n, bf14b = "v14" }

        xs = [ n ]

    in
    "ProbeB.fb14:" ++ Debug.toString v ++ Debug.toString xs


fb15 : Int -> String
fb15 n =
    let
        v = (if modBy 2 n == 0 then Cb15x n else Cb15y "w15" (Just n))

        xs = List.map (\x -> x * n + 15) [ 1, 2, 3 ]

        _ = Debug.log "ProbeB.fb15" v

    in
    "ProbeB.fb15:" ++ Debug.toString v ++ Debug.toString xs


run : Int -> List String
run n =
    [ fb0 n
    , fb1 n
    , fb2 n
    , fb3 n
    , fb4 n
    , fb5 n
    , fb6 n
    , fb7 n
    , fb8 n
    , fb9 n
    , fb10 n
    , fb11 n
    , fb12 n
    , fb13 n
    , fb14 n
    , fb15 n
    ]
