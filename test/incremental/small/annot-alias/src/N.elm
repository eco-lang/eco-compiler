module N exposing (Name, chars, toChars)


type alias Name =
    String


toChars : Name -> List Char
toChars =
    String.toList


chars : Name -> List Char
chars name =
    List.reverse (String.toList name)
