import os
M={}
def m(name, src): M[name]=src.strip('\n')+'\n'
# ---- cluster shape
m('ShapeT','''
module ShapeT exposing (..)


type Colour
    = Red
    | Green
    | Blue


type Shape
    = Circle Float
    | Rect Int Int
    | Tag Colour String
    | Dot


type Wrap
    = Wrap Int


type alias Styled =
    { shape : Shape, colour : Colour, z : Int }


unit : Shape
unit =
    Rect 1 1


palette : List Colour
palette =
    [ Red, Green, Blue ]


unwrap : Wrap -> Int
unwrap (Wrap n) =
    n
''')
m('ShapeOps','''
module ShapeOps exposing (..)

import ShapeT exposing (..)


area : Shape -> Float
area s =
    case s of
        Circle r ->
            r * r * 3

        Rect a b ->
            toFloat (a * b)

        Tag _ _ ->
            0

        Dot ->
            1


next : Colour -> Colour
next c =
    case c of
        Red ->
            Green

        Green ->
            Blue

        Blue ->
            Red


grow : Int -> Shape -> Shape
grow n s =
    case s of
        Rect a b ->
            Rect (a + n) (b + n)

        other ->
            other


restyle : (Shape -> Shape) -> Styled -> Styled
restyle f st =
    { st | shape = f st.shape, z = st.z + 1 }


rewrap : (Int -> Int) -> Wrap -> Wrap
rewrap f w =
    Wrap (f (unwrap w))
''')
m('ShapeUse','''
module ShapeUse exposing (results)

import ShapeOps
import ShapeT exposing (Colour(..), Shape(..), Styled, Wrap(..))


mk : Int -> Styled
mk n =
    { shape = Rect n 2, colour = Red, z = n }


loop : Int -> Styled -> Styled
loop n st =
    if n <= 0 then
        st

    else
        loop (n - 1) (ShapeOps.restyle (ShapeOps.grow n) st)


results : Int -> List String
results n =
    [ String.fromFloat (ShapeOps.area (loop n (mk n)).shape)
    , String.fromInt (ShapeT.unwrap (ShapeOps.rewrap (\\k -> k + n) (Wrap 4)))
    , String.fromInt (List.length (List.filter (\\c -> ShapeOps.next c == Blue) ShapeT.palette))
    , String.fromFloat (List.sum (List.map ShapeOps.area [ Circle 2, ShapeT.unit, Tag Green "x", Dot ]))
    ]
''')
# ---- cluster bank (records)
m('BankT','''
module BankT exposing (..)


type alias Account =
    { owner : String, balance : Int, log : List Entry }


type alias Entry =
    { amount : Int, note : Maybe String }


type alias Named a =
    { a | owner : String }


empty : Account
empty =
    { owner = "nobody", balance = 0, log = [] }


rename : String -> Named a -> Named a
rename s r =
    { r | owner = s }


label : Named a -> String
label r =
    "<" ++ r.owner ++ ">"
''')
m('BankOps','''
module BankOps exposing (deposit, history, transfer)

import BankT exposing (Account, Entry)


deposit : Int -> Account -> Account
deposit n acc =
    { acc | balance = acc.balance + n, log = { amount = n, note = Nothing } :: acc.log }


withdraw : Int -> Account -> Result String Account
withdraw n acc =
    if n > acc.balance then
        Err ("short by " ++ String.fromInt (n - acc.balance))

    else
        Ok { acc | balance = acc.balance - n, log = { amount = negate n, note = Just "out" } :: acc.log }


transfer : Int -> Account -> Account -> Result String ( Account, Account )
transfer n a b =
    withdraw n a
        |> Result.map (\\a2 -> ( a2, deposit n b ))


history : Account -> List Int
history acc =
    List.map .amount acc.log
''')
m('BankUse','''
module BankUse exposing (results)

import BankOps
import BankT exposing (Account)


people : List Account
people =
    [ BankT.rename "ann" BankT.empty, BankT.rename "bob" BankT.empty ]


results : Int -> List String
results n =
    let
        a =
            BankOps.deposit (n * 10) BankT.empty

        shown r =
            case r of
                Ok ( x, y ) ->
                    BankT.label x ++ String.fromInt (x.balance - y.balance)

                Err e ->
                    e
    in
    [ shown (BankOps.transfer n a BankT.empty)
    , shown (BankOps.transfer 1000 a BankT.empty)
    , String.join "/" (List.map BankT.label people)
    , BankT.label { owner = "tmp", extra = n }
    , String.fromInt (List.sum (BankOps.history a))
    ]
''')
# ---- cluster tree
m('Tree','''
module Tree exposing (Tree(..), foldr, fromList, insert, map, size)


type Tree a
    = Leaf
    | Node (Tree a) a (Tree a)


insert : comparable -> Tree comparable -> Tree comparable
insert x t =
    case t of
        Leaf ->
            Node Leaf x Leaf

        Node l y r ->
            case compare x y of
                LT ->
                    Node (insert x l) y r

                GT ->
                    Node l y (insert x r)

                EQ ->
                    t


fromList : List comparable -> Tree comparable
fromList xs =
    List.foldl insert Leaf xs


map : (a -> b) -> Tree a -> Tree b
map f t =
    case t of
        Leaf ->
            Leaf

        Node l x r ->
            Node (map f l) (f x) (map f r)


foldr : (a -> b -> b) -> b -> Tree a -> b
foldr f acc t =
    case t of
        Leaf ->
            acc

        Node l x r ->
            foldr f (f x (foldr f acc r)) l


size : Tree a -> Int
size t =
    foldr (\\_ n -> n + 1) 0 t
''')
m('TreeUse','''
module TreeUse exposing (results)

import Tree exposing (Tree(..))


words : List String
words =
    [ "delta", "alpha", "gamma", "beta" ]


toList : Tree a -> List a
toList t =
    Tree.foldr (::) [] t


depth : Tree a -> Int
depth t =
    case t of
        Leaf ->
            0

        Node l _ r ->
            1 + max (depth l) (depth r)


results : Int -> List String
results n =
    [ String.join "," (toList (Tree.fromList words))
    , String.fromInt (Tree.size (Tree.fromList (List.range 1 n)))
    , String.join "," (List.map String.fromInt (toList (Tree.map (\\k -> k * n) (Tree.fromList [ 3, 1, 2 ]))))
    , String.fromInt (depth (Tree.fromList [ ( 1, "a" ), ( 2, "b" ) ]))
    ]
''')
# ---- cluster text
m('TextLex','''
module TextLex exposing (Token(..), lex)


type Token
    = Num Int
    | Word String
    | Sym Char


lex : List Char -> List Token
lex cs =
    case cs of
        [] ->
            []

        c :: rest ->
            if Char.isDigit c then
                number (Char.toCode c - 48) rest

            else if Char.isAlpha c then
                word [ c ] rest

            else if c == ' ' then
                lex rest

            else
                Sym c :: lex rest


number : Int -> List Char -> List Token
number acc cs =
    case cs of
        c :: rest ->
            if Char.isDigit c then
                number (acc * 10 + Char.toCode c - 48) rest

            else
                Num acc :: lex cs

        [] ->
            [ Num acc ]


word : List Char -> List Char -> List Token
word acc cs =
    case cs of
        c :: rest ->
            if Char.isAlpha c then
                word (c :: acc) rest

            else
                Word (String.fromList (List.reverse acc)) :: lex cs

        [] ->
            [ Word (String.fromList (List.reverse acc)) ]
''')
m('TextFmt','''
module TextFmt exposing (keyword, pad, show)

import TextLex exposing (Token(..))


show : Token -> String
show t =
    case t of
        Num n ->
            "#" ++ String.fromInt n

        Word w ->
            keyword w

        Sym c ->
            String.fromChar c


keyword : String -> String
keyword w =
    case w of
        "let" ->
            "LET"

        "in" ->
            "IN"

        "" ->
            "EMPTY"

        _ ->
            w


pad : Int -> String -> String
pad n s =
    String.padLeft n '.' s
''')
m('TextUse','''
module TextUse exposing (results)

import TextFmt
import TextLex


source : String
source =
    "let x = 42 + y in x * 7"


vowel : Char -> Bool
vowel c =
    case c of
        'a' ->
            True

        'e' ->
            True

        'i' ->
            True

        _ ->
            False


results : Int -> List String
results n =
    [ String.join " " (List.map TextFmt.show (TextLex.lex (String.toList source)))
    , TextFmt.pad (n + 5) "ab"
    , String.filter (vowel >> not) "a tie in here"
    , String.fromInt (String.foldl (\\c k -> k * 2 + Char.toCode c) n "xyz")
    ]
''')
# ---- cluster json
m('JsonT','''
module JsonT exposing (..)

import Dict exposing (Dict)


type Role
    = Admin
    | User Int


type alias Person =
    { name : String, age : Int, tags : List String, role : Role }


type alias Book =
    { people : Dict String Person, rev : Maybe Int }
''')
m('JsonCodec','''
module JsonCodec exposing (decodeBook, encodeBook)

import Dict
import Json.Decode as D
import Json.Encode as E
import JsonT exposing (Book, Person, Role(..))


role : D.Decoder Role
role =
    D.field "kind" D.string
        |> D.andThen
            (\\k ->
                case k of
                    "admin" ->
                        D.succeed Admin

                    "user" ->
                        D.map User (D.field "id" D.int)

                    _ ->
                        D.fail ("bad role " ++ k)
            )


person : D.Decoder Person
person =
    D.map4 Person
        (D.field "name" D.string)
        (D.field "age" D.int)
        (D.field "tags" (D.list D.string))
        (D.field "role" role)


decodeBook : D.Decoder Book
decodeBook =
    D.map2 Book (D.field "people" (D.dict person)) (D.maybe (D.field "rev" D.int))


encodeRole : Role -> E.Value
encodeRole r =
    case r of
        Admin ->
            E.object [ ( "kind", E.string "admin" ) ]

        User n ->
            E.object [ ( "kind", E.string "user" ), ( "id", E.int n ) ]


encodePerson : Person -> E.Value
encodePerson p =
    E.object
        [ ( "name", E.string p.name )
        , ( "age", E.int p.age )
        , ( "tags", E.list E.string p.tags )
        , ( "role", encodeRole p.role )
        ]


encodeBook : Book -> E.Value
encodeBook b =
    E.object
        [ ( "people", E.object (List.map (\\( k, v ) -> ( k, encodePerson v )) (Dict.toList b.people)) )
        , ( "rev", Maybe.withDefault E.null (Maybe.map E.int b.rev) )
        ]
''')
m('JsonUse','''
module JsonUse exposing (results)

import Dict
import Json.Decode as D
import Json.Encode as E
import JsonCodec
import JsonT exposing (Book, Role(..))


book : Int -> Book
book n =
    { people =
        Dict.fromList
            [ ( "a", { name = "Ann", age = n, tags = [ "x", "y" ], role = Admin } )
            , ( "b", { name = "Bob", age = n * 2, tags = [], role = User n } )
            ]
    , rev = Just n
    }


results : Int -> List String
results n =
    let
        text =
            E.encode 0 (JsonCodec.encodeBook (book n))
    in
    [ text
    , case D.decodeString JsonCodec.decodeBook text of
        Ok b ->
            String.fromInt (Dict.foldl (\\_ p k -> k + p.age) 0 b.people)

        Err e ->
            D.errorToString e
    ]
''')
# ---- cluster fun
m('FunT','''
module FunT exposing (..)


type Step a
    = Pure (a -> a)
    | Choice (a -> Bool) (Step a) (Step a)
    | Seq (List (Step a))


type alias Handler =
    { name : String, run : Int -> Int }


run : Step a -> a -> a
run step x =
    case step of
        Pure f ->
            f x

        Choice p a b ->
            if p x then
                run a x

            else
                run b x

        Seq steps ->
            List.foldl run x steps


twice : (a -> a) -> a -> a
twice f =
    f >> f
''')
m('FunReg','''
module FunReg exposing (find, handlers)

import FunT exposing (Handler)


handlers : List Handler
handlers =
    [ { name = "inc", run = \\n -> n + 1 }
    , { name = "dbl", run = (*) 2 }
    , { name = "neg", run = negate }
    , { name = "sq", run = square }
    ]


square : Int -> Int
square n =
    n * n


find : String -> Maybe Handler
find s =
    List.head (List.filter (\\h -> h.name == s) handlers)
''')
m('FunUse','''
module FunUse exposing (results)

import FunReg
import FunT exposing (Step(..))


collatz : Step Int
collatz =
    Choice (\\n -> modBy 2 n == 0) (Pure (\\n -> n // 2)) (Pure (\\n -> 3 * n + 1))


apply : String -> Int -> Int
apply s n =
    case FunReg.find s of
        Just h ->
            h.run n

        Nothing ->
            n


results : Int -> List String
results n =
    [ String.fromInt (FunT.run (Seq (List.repeat n collatz)) 7)
    , String.fromInt (FunT.twice (apply "dbl") n)
    , String.fromInt (List.foldl apply n [ "inc", "neg", "sq", "zzz" ])
    , FunT.twice (String.append "o") "k"
    ]
''')
# ---- cluster num
m('NumGen','''
module NumGen exposing (..)


sumBy : (a -> number) -> List a -> number
sumBy f xs =
    List.foldl (\\x acc -> acc + f x) 0 xs


poly : number -> number -> number
poly a b =
    a * a + 3 * b


clampTo : comparable -> comparable -> comparable
clampTo lim x =
    if x > lim then
        lim

    else
        x


glue : appendable -> appendable -> appendable
glue a b =
    a ++ b ++ a


power : number -> Int -> number
power b n =
    if n <= 0 then
        1

    else
        b * power b (n - 1)
''')
m('NumInt','''
module NumInt exposing (gcd, results)

import NumGen


gcd : Int -> Int -> Int
gcd a b =
    if b == 0 then
        a

    else
        gcd b (modBy b a)


isEven : Int -> Bool
isEven n =
    if n == 0 then
        True

    else
        isOdd (n - 1)


isOdd : Int -> Bool
isOdd n =
    if n == 0 then
        False

    else
        isEven (n - 1)


results : Int -> List String
results n =
    [ String.fromInt (NumGen.sumBy (\\k -> k * k) (List.range 1 n))
    , String.fromInt (NumGen.poly n 2)
    , String.fromInt (gcd (n * 12) 18)
    , String.fromInt (NumGen.power 2 n)
    , if isEven n then
        "even"

      else
        "odd"
    ]
''')
m('NumFloat','''
module NumFloat exposing (results)

import NumGen


tau : Float
tau =
    2 * pi


newton : Float -> Float -> Int -> Float
newton target guess n =
    if n <= 0 then
        guess

    else
        newton target ((guess + target / guess) / 2) (n - 1)


results : Int -> List String
results n =
    let
        x =
            toFloat n
    in
    [ String.fromFloat (NumGen.poly x 0.5)
    , String.fromInt (round (newton x 1 8 * 1000))
    , String.fromInt (round (NumGen.sumBy (\\k -> k * tau) [ 1, x ]))
    , NumGen.glue "a" "b"
    , String.fromInt (List.length (NumGen.glue [ n ] [ 1, 2 ]))
    , NumGen.clampTo "m" "z"
    , String.fromFloat (NumGen.power x 3)
    ]
''')
# ---- cluster bytes
m('BytEnc','''
module BytEnc exposing (Msg(..), encode)

import Bytes exposing (Endianness(..))
import Bytes.Encode as BE


type Msg
    = Ping
    | Data Int String
    | Pair Msg Msg


encode : Msg -> BE.Encoder
encode msg =
    case msg of
        Ping ->
            BE.unsignedInt8 0

        Data n s ->
            BE.sequence
                [ BE.unsignedInt8 1
                , BE.signedInt32 BE n
                , BE.unsignedInt32 BE (BE.getStringWidth s)
                , BE.string s
                ]

        Pair a b ->
            BE.sequence [ BE.unsignedInt8 2, encode a, encode b ]
''')
m('BytDec','''
module BytDec exposing (decoder)

import BytEnc exposing (Msg(..))
import Bytes exposing (Endianness(..))
import Bytes.Decode as BD


decoder : BD.Decoder Msg
decoder =
    BD.unsignedInt8 |> BD.andThen body


body : Int -> BD.Decoder Msg
body tag =
    case tag of
        0 ->
            BD.succeed Ping

        1 ->
            BD.map2 Data (BD.signedInt32 BE) (BD.unsignedInt32 BE |> BD.andThen BD.string)

        2 ->
            BD.map2 Pair (BD.lazy (\\_ -> decoder)) (BD.lazy (\\_ -> decoder))

        _ ->
            BD.fail
''')
m('BytUse','''
module BytUse exposing (results)

import BytDec
import BytEnc exposing (Msg(..))
import Bytes
import Bytes.Decode as BD
import Bytes.Encode as BE


show : Msg -> String
show m =
    case m of
        Ping ->
            "ping"

        Data n s ->
            s ++ String.fromInt n

        Pair a b ->
            "(" ++ show a ++ " " ++ show b ++ ")"


results : Int -> List String
results n =
    let
        bytes =
            BE.encode (BytEnc.encode (Pair (Data n "hey") (Pair Ping (Data 7 ""))))
    in
    [ String.fromInt (Bytes.width bytes)
    , Maybe.withDefault "none" (Maybe.map show (BD.decode BytDec.decoder bytes))
    ]
''')
# lazy exists? patched below
# ---- cluster arr/set
m('Grid','''
module Grid exposing (Grid, count, get, make, set)

import Array exposing (Array)


type alias Grid a =
    { w : Int, cells : Array a }


make : Int -> Int -> a -> Grid a
make w h x =
    { w = w, cells = Array.repeat (w * h) x }


get : Int -> Int -> Grid a -> Maybe a
get x y g =
    Array.get (y * g.w + x) g.cells


set : Int -> Int -> a -> Grid a -> Grid a
set x y v g =
    { g | cells = Array.set (y * g.w + x) v g.cells }


count : (a -> Bool) -> Grid a -> Int
count p g =
    Array.foldl
        (\\c n ->
            if p c then
                n + 1

            else
                n
        )
        0
        g.cells
''')
m('GridUse','''
module GridUse exposing (results)

import Grid exposing (Grid)
import Set exposing (Set)


type Cell
    = Dead
    | Alive


walk : Int -> Grid Cell -> Grid Cell
walk n g =
    if n <= 0 then
        g

    else
        walk (n - 1) (Grid.set (modBy 4 n) (modBy 3 (n * 2)) Alive g)


seen : Int -> Set Int
seen n =
    Set.fromList (List.map (modBy 5) (List.range 0 n))


pairs : Set ( Int, Char )
pairs =
    Set.fromList [ ( 1, 'a' ), ( 2, 'b' ), ( 1, 'a' ) ]


results : Int -> List String
results n =
    [ String.fromInt (Grid.count ((==) Alive) (walk n (Grid.make 4 3 Dead)))
    , String.fromInt (Set.size (seen n))
    , String.fromInt (Set.size pairs)
    , case Grid.get 1 1 (Grid.set 1 1 "q" (Grid.make 2 2 "-")) of
        Just s ->
            s

        Nothing ->
            "?"
    ]
''')
# ---- phantom
m('Phan','''
module Phan exposing (Feet, Id(..), Metres, Qty(..), User, add, scale, toFloat_)


type Qty unit
    = Qty Float


type Metres
    = Metres


type Feet
    = Feet


type User
    = User


type Id tag
    = Id Int


add : Qty u -> Qty u -> Qty u
add (Qty a) (Qty b) =
    Qty (a + b)


scale : Float -> Qty u -> Qty u
scale k (Qty a) =
    Qty (k * a)


toFloat_ : Qty u -> Float
toFloat_ (Qty a) =
    a
''')
m('PhanUse','''
module PhanUse exposing (results)

import Phan exposing (Feet, Id(..), Metres, Qty(..), User)


road : Qty Metres
road =
    Qty 100


toFeet : Qty Metres -> Qty Feet
toFeet q =
    Qty (Phan.toFloat_ q * 3)


ids : List (Id User)
ids =
    [ Id 3, Id 4 ]


results : Int -> List String
results n =
    [ String.fromFloat (Phan.toFloat_ (toFeet (Phan.add road (Phan.scale (toFloat n) road))))
    , String.fromInt (List.length (List.filter (\\i -> i == Id 3) ids))
    ]
''')
# ---- duplicates: same names, no import between
m('DupA','''
module DupA exposing (results)


type Msg
    = Go Int
    | Stop


type alias Model =
    { count : Int, last : Msg }


update : Msg -> Model -> Model
update msg model =
    case msg of
        Go n ->
            { model | count = model.count + n, last = msg }

        Stop ->
            { model | last = Stop }


show : Msg -> String
show msg =
    case msg of
        Go n ->
            "go" ++ String.fromInt n

        Stop ->
            "stop"


helper : List a -> Int -> Int
helper xs acc =
    case xs of
        [] ->
            acc

        _ :: rest ->
            helper rest (acc + 1)


results : Int -> List String
results n =
    let
        m =
            List.foldl update { count = 0, last = Stop } [ Go n, Go 2, Stop, Go 1 ]
    in
    [ String.fromInt m.count, show m.last, String.fromInt (helper [ Go 1, Stop ] n) ]
''')
m('DupB','''
module DupB exposing (results)


type Msg
    = Go String
    | Wait Int Int
    | Stop


type alias Model =
    { count : Int, last : List Msg }


update : Msg -> Model -> Model
update msg model =
    case msg of
        Go _ ->
            { model | count = model.count + 1, last = msg :: model.last }

        Wait a b ->
            { model | count = model.count + a * b }

        Stop ->
            { model | last = [] }


show : Msg -> String
show msg =
    case msg of
        Go s ->
            "go " ++ s

        Wait _ _ ->
            "wait"

        Stop ->
            "stop"


helper : List a -> Int -> Int
helper xs acc =
    case xs of
        [] ->
            acc

        _ :: rest ->
            helper rest (acc + 1)


results : Int -> List String
results n =
    let
        m =
            List.foldl update { count = 0, last = [] } [ Go "a", Wait n 2, Go "b" ]
    in
    [ String.fromInt m.count, String.join "," (List.map show m.last), String.fromInt (helper m.last 10) ]
''')
# ---- parser combinators by hand + elm/parser
m('Pars','''
module Pars exposing (Expr(..), eval, expr)

import Parser exposing ((|.), (|=), Parser)


type Expr
    = Lit Int
    | Add Expr Expr
    | Mul Expr Expr


expr : Parser Expr
expr =
    term |> Parser.andThen (\\t -> Parser.loop t (more '+' Add term))


term : Parser Expr
term =
    atom |> Parser.andThen (\\t -> Parser.loop t (more '*' Mul atom))


atom : Parser Expr
atom =
    Parser.map Lit Parser.int


more : Char -> (Expr -> Expr -> Expr) -> Parser Expr -> Expr -> Parser (Parser.Step Expr Expr)
more c f p left =
    Parser.oneOf
        [ Parser.succeed (\\right -> Parser.Loop (f left right))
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
''')
m('ParsUse','''
module ParsUse exposing (results)

import Parser
import Pars


results : Int -> List String
results n =
    [ case Parser.run Pars.expr ("2*3+" ++ String.fromInt n) of
        Ok e ->
            String.fromInt (Pars.eval e)

        Err _ ->
            "error"
    ]
''')
# ---- state monad / closures / local recursion
m('State','''
module State exposing (State, andThen, get, map, put, run, traverse)


type State s a
    = State (s -> ( a, s ))


run : s -> State s a -> ( a, s )
run s (State f) =
    f s


succeed : a -> State s a
succeed a =
    State (\\s -> ( a, s ))


get : State s s
get =
    State (\\s -> ( s, s ))


put : s -> State s ()
put s =
    State (\\_ -> ( (), s ))


andThen : (a -> State s b) -> State s a -> State s b
andThen f (State g) =
    State
        (\\s ->
            let
                ( a, s2 ) =
                    g s
            in
            run s2 (f a)
        )


map : (a -> b) -> State s a -> State s b
map f st =
    andThen (f >> succeed) st


traverse : (a -> State s b) -> List a -> State s (List b)
traverse f xs =
    case xs of
        [] ->
            succeed []

        x :: rest ->
            f x |> andThen (\\y -> map ((::) y) (traverse f rest))
''')
m('StateUse','''
module StateUse exposing (results)

import State exposing (State)


fresh : State Int Int
fresh =
    State.get |> State.andThen (\\n -> State.map (always n) (State.put (n + 1)))


tag : String -> State Int String
tag s =
    State.map (\\n -> s ++ String.fromInt n) fresh


results : Int -> List String
results n =
    let
        ( names, last ) =
            State.run n (State.traverse tag [ "a", "b", "c" ])

        go k acc =
            if k <= 0 then
                acc

            else
                go (k - 1) (acc + k * last)
    in
    [ String.join "" names, String.fromInt (go n 0) ]
''')
# ---- constants
m('Consts','''
module Consts exposing (..)


primes : List Int
primes =
    [ 2, 3, 5, 7, 11 ]


table : List ( Int, String )
table =
    [ ( 1, "one" ), ( 2, "two" ), ( 3, "three" ) ]


limit : Int
limit =
    12


greeting : String
greeting =
    "hello" ++ " " ++ "world"


matrix : { rows : List (List Int), name : String }
matrix =
    { rows = [ [ 1, 0 ], [ 0, 1 ] ], name = "id" }


total : Int
total =
    List.sum primes
''')
m('ConstUse','''
module ConstUse exposing (results)

import Consts


lookup : Int -> List ( Int, a ) -> Maybe a
lookup k xs =
    case xs of
        [] ->
            Nothing

        ( j, v ) :: rest ->
            if j == k then
                Just v

            else
                lookup k rest


results : Int -> List String
results n =
    [ Maybe.withDefault "many" (lookup n Consts.table)
    , String.fromInt (Consts.limit * n + Consts.total)
    , Consts.greeting
    , String.fromInt (List.sum (List.map List.sum Consts.matrix.rows))
    ]
''')
# ---- kernel values & higher order
m('Hof','''
module Hof exposing (results)


compose3 : (a -> b) -> (b -> c) -> (c -> d) -> a -> d
compose3 f g h =
    f >> g >> h


zipWith : (a -> b -> c) -> List a -> List b -> List c
zipWith f xs ys =
    List.map2 f xs ys


fns : List (Float -> Float)
fns =
    [ sqrt, sin, cos, abs ]


pick : Bool -> Int -> Int -> Int
pick b =
    if b then
        (+)

    else
        max


results : Int -> List String
results n =
    [ String.fromInt (List.sum (zipWith (*) [ 1, 2, 3 ] [ n, n, n ]))
    , String.join "|" (zipWith String.repeat [ 1, 2 ] [ "a", "b" ])
    , String.fromInt (round (List.sum (List.map (\\f -> f 4) fns)))
    , compose3 String.fromInt String.reverse (String.append "r") (n * 12)
    , String.fromInt (pick (n > 2) n 40)
    ]
''')
# ---- sets of equality on structures
m('Eqs','''
module Eqs exposing (results)


type Key
    = Key Int String
    | None


type alias Pt =
    { x : Int, y : Float }


same : a -> a -> String
same a b =
    if a == b then
        "="

    else
        "/"


results : Int -> List String
results n =
    [ same (Key n "a") (Key 3 "a")
    , same { x = n, y = 1.5 } { x = 3, y = 1.5 }
    , same [ Just n, Nothing ] [ Just 3, Nothing ]
    , same ( n, 'c', "s" ) ( 4, 'c', "s" )
    , same (Pt 1 2) (Pt 1 2)
    , String.fromInt (List.length (List.sort [ ( n, "b" ), ( n, "a" ) ]))
    ]
''')
# ---- dict generic
m('Bag','''
module Bag exposing (Bag, add, empty, toList)

import Dict exposing (Dict)


type Bag k
    = Bag (Dict k Int)


empty : Bag k
empty =
    Bag Dict.empty


add : comparable -> Bag comparable -> Bag comparable
add k (Bag d) =
    Bag (Dict.update k (\\m -> Just (Maybe.withDefault 0 m + 1)) d)


toList : Bag k -> List ( k, Int )
toList (Bag d) =
    Dict.toList d
''')
m('BagUse','''
module BagUse exposing (results)

import Bag


results : Int -> List String
results n =
    [ String.join ","
        (List.map (\\( k, v ) -> String.fromChar k ++ String.fromInt v)
            (Bag.toList (String.foldl Bag.add Bag.empty "banana"))
        )
    , String.fromInt (List.length (Bag.toList (List.foldl Bag.add Bag.empty [ n, n, 1 ])))
    ]
''')
# ---- effects and ports
m('Ports','''
port module Ports exposing (..)

import Json.Encode as E


port sendInt : Int -> Cmd msg


port sendRec : { a : Int, b : List String } -> Cmd msg


port sendVal : E.Value -> Cmd msg


port recvInt : (Int -> msg) -> Sub msg


port recvPair : (( String, Maybe Float ) -> msg) -> Sub msg
''')
m('Effects','''
module Effects exposing (Eff(..), chain, perform)

import Json.Encode as E
import Ports
import Task exposing (Task)


type Eff
    = Later Int
    | Fail String
    | Both Eff Eff


chain : Int -> Task String Int
chain n =
    Task.succeed n
        |> Task.map (\\k -> k * 2)
        |> Task.andThen
            (\\k ->
                if k > 100 then
                    Task.fail "big"

                else
                    Task.succeed (k + 1)
            )


perform : (Result String Int -> msg) -> Eff -> Cmd msg
perform f e =
    case e of
        Later n ->
            Task.attempt f (chain n)

        Fail s ->
            Cmd.batch [ Ports.sendVal (E.string s), Ports.sendRec { a = 1, b = [ s ] } ]

        Both a b ->
            Cmd.batch [ perform f a, perform f b ]
''')
uses=['ShapeUse','BankUse','TreeUse','TextUse','JsonUse','FunUse','NumInt','NumFloat','BytUse','GridUse','PhanUse','DupA','DupB','ParsUse','StateUse','ConstUse','Hof','Eqs','BagUse']
m('Main','''
module Main exposing (main)

%s
import Effects exposing (Eff(..))
import Platform
import Ports
import Task


type Msg
    = Start Int
    | Done (Result String Int)
    | Pair ( String, Maybe Float )


suites : List ( String, Int -> List String )
suites =
    [ %s
    ]


render : Int -> String
render n =
    String.join "\\n" (List.map (\\( name, f ) -> name ++ ": " ++ String.join ";" (f n)) suites)


init : () -> ( Int, Cmd Msg )
init _ =
    ( 0, Task.perform Start (Task.succeed 3) )


update : Msg -> Int -> ( Int, Cmd Msg )
update msg model =
    case msg of
        Start n ->
            let
                _ =
                    Debug.log "R" (render n)
            in
            ( n, Effects.perform Done (Both (Later n) (Both (Later 90) (Fail "no"))) )

        Done r ->
            let
                _ =
                    Debug.log "D" r
            in
            ( model + 1, Cmd.none )

        Pair _ ->
            ( model, Ports.sendInt model )


subscriptions : Int -> Sub Msg
subscriptions n =
    if n < 0 then
        Sub.batch [ Ports.recvInt Start, Ports.recvPair Pair ]

    else
        Sub.none


main : Program () Int Msg
main =
    Platform.worker { init = init, update = update, subscriptions = subscriptions }
''' % ('\n'.join('import '+u for u in uses), '\n    , '.join('( "%s", %s.results )'%(u,u) for u in uses)))
# Bytes.Decode has no lazy
M['BytDec']=M['BytDec'].replace('BD.map2 Pair (BD.lazy (\\_ -> decoder)) (BD.lazy (\\_ -> decoder))','BD.map2 Pair again again').rstrip('\n')+'''


again : BD.Decoder Msg
again =
    BD.succeed () |> BD.andThen (\\_ -> BD.unsignedInt8 |> BD.andThen body)
'''
UNF='''module Unfixed exposing (results)

import Array
import Dict
import Json.Decode as D
import Set
import Task


type Box a
    = Box a
    | Hollow


type Tagged t
    = Tagged String Int


type alias Ops a =
    { wrap : a -> List a, name : String, size : List a -> Int }


ops : Ops a
ops =
    { wrap = \\x -> [ x, x ], name = "ops", size = List.length }


hollow : Box a
hollow =
    Hollow


tagged : Tagged t
tagged =
    Tagged "tag" 5


isHollow : Box a -> Bool
isHollow b =
    case b of
        Hollow ->
            True

        Box _ ->
            False


tagText : Tagged t -> String
tagText (Tagged s n) =
    s ++ String.fromInt n


const2 : a -> b -> c -> b
const2 _ y _ =
    y


results : Int -> List String
results n =
    [ String.fromInt (List.length (List.map (\\x -> x) []))
    , String.fromInt (Dict.size Dict.empty + Set.size Set.empty + Array.length Array.empty)
    , if isHollow hollow then
        tagText tagged

      else
        "full"
    , case Result.toMaybe (Ok n) of
        Just k ->
            String.fromInt k

        Nothing ->
            "none"
    , ops.name ++ String.fromInt (ops.size (ops.wrap (Just ops.name)))
    , const2 Nothing "mid" []
    , if [] == List.filter (always True) [] then
        "eq"

      else
        "ne"
    , case D.decodeString (D.fail "x") "1" of
        Ok _ ->
            "ok"

        Err _ ->
            "err"
    , Tuple.second ( Nothing, "snd" )
    , String.fromInt (List.foldl (\\_ k -> k + 1) n [ Nothing, Nothing ])
    ]
'''
def direct():
    d=dict(M); d['Unfixed']=UNF; d['Main']=d['Main'].replace('import Effects','import Unfixed\nimport Effects',1); us=uses+['Unfixed']; s=d['Main']; a=s.index('suites :'); b=s.index('init :')
    d['Main']=s[:a]+'''line : String -> List String -> String
line name xs =
    name ++ ": " ++ String.join ";" xs


render : Int -> String
render n =
    String.join "\\n"
        [ %s
        ]


''' .replace('        [ %s\n        ]','    [ %s\n    ]')% '\n    , '.join('line "%s" (%s.results n)'%(u,u) for u in us)+s[b:]
    return d
if __name__=='__main__':
    for k,s in M.items(): open('/tmp/rel/hunt/zoo/src/%s.elm'%k,'w').write(s)
    print(len(M))
