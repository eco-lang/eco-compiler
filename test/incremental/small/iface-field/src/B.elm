module B exposing (Counter, start)


type alias Counter =
    { n : Int, name : String }


start : Counter
start =
    { n = 1, name = "a" }
