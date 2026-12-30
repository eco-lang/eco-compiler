module Pars exposing (Expr(..), eval, expr)

import Parser exposing ((|.), (|=), Parser)


type Expr
    = Lit Int
    | Add Expr Expr
    | Mul Expr Expr


expr : Parser Expr
expr =
    term |> Parser.andThen (\t -> Parser.loop t (more '+' Add term))


term : Parser Expr
term =
    atom |> Parser.andThen (\t -> Parser.loop t (more '*' Mul atom))


atom : Parser Expr
atom =
    Parser.map Lit Parser.int


more : Char -> (Expr -> Expr -> Expr) -> Parser Expr -> Expr -> Parser (Parser.Step Expr Expr)
more c f p left =
    Parser.oneOf
        [ Parser.succeed (\right -> Parser.Loop (f left right))
            |. Parser.symbol (String.fromChar c)
            |= p
        , Parser.succeed (Parser.Done left)
        ]


eval : Expr -> Int
eval e =
    case e of
        Lit n ->
            n

        Add a b ->
            eval a + eval b

        Mul a b ->
            eval a * eval b
