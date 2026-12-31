module P exposing (..)


type Parser context problem value =
  Parser (State context -> PStep context problem value)


type PStep context problem value
  = Good Bool value (State context)
  | Bad Bool (Bag context problem)


type alias State context =
  { offset : Int
  , context : List (Located context)
  }


type alias Located context =
  { row : Int
  , col : Int
  , context : context
  }


type alias DeadEnd context problem =
  { row : Int
  , col : Int
  , problem : problem
  , contextStack : List { row : Int, col : Int, context : context }
  }


type Bag c x
  = Empty
  | AddRight (Bag c x) (DeadEnd c x)
  | Append (Bag c x) (Bag c x)


fromState : State c -> x -> Bag c x
fromState s x =
  AddRight Empty (DeadEnd 1 1 x s.context)


succeed : a -> Parser c x a
succeed a =
  Parser <| \s ->
    Good False a s


map : (a -> b) -> Parser c x a -> Parser c x b
map func (Parser parse) =
  Parser <| \s0 ->
    case parse s0 of
      Good p a s1 ->
        Good p (func a) s1

      Bad p x ->
        Bad p x


map2 : (a -> b -> value) -> Parser c x a -> Parser c x b -> Parser c x value
map2 func (Parser parseA) (Parser parseB) =
  Parser <| \s0 ->
    case parseA s0 of
      Bad p x ->
        Bad p x

      Good p1 a s1 ->
        case parseB s1 of
          Bad p2 x ->
            Bad p2 x

          Good p2 b s2 ->
            Good p1 (func a b) s2


oneOf : List (Parser c x a) -> Parser c x a
oneOf parsers =
  Parser <| \s -> oneOfHelp s Empty parsers


oneOfHelp : State c -> Bag c x -> List (Parser c x a) -> PStep c x a
oneOfHelp s0 bag parsers =
  case parsers of
    [] ->
      Bad False bag

    Parser parse :: remainingParsers ->
      case parse s0 of
        Good _ _ _ as step ->
          step

        Bad p x as step ->
          oneOfHelp s0 x remainingParsers


loop : state -> (state -> Parser c x (Step state a)) -> Parser c x a
loop state callback =
  Parser <| \s ->
    loopHelp False state callback s


loopHelp : Bool -> state -> (state -> Parser c x (Step state a)) -> State c -> PStep c x a
loopHelp p state callback s0 =
  let
    (Parser parse) =
      callback state
  in
  case parse s0 of
    Good p1 step s1 ->
      case step of
        Loop newState ->
          loopHelp (p || p1) newState callback s1

        Done result ->
          Good (p || p1) result s1

    Bad p1 x ->
      Bad (p || p1) x


type Step state a
  = Loop state
  | Done a


ignorer : Parser c x keep -> Parser c x ignore -> Parser c x keep
ignorer keepParser ignoreParser =
  map2 always keepParser ignoreParser


type Trailing = Forbidden | Optional | Mandatory


sequence
  : { start : Token x
    , separator : Token x
    , end : Token x
    , spaces : Parser c x ()
    , item : Parser c x a
    , trailing : Trailing
    }
  -> Parser c x (List a)
sequence i =
  sequenceEnd (token i.end) i.spaces i.item (token i.separator) i.trailing


sequenceEnd : Parser c x () -> Parser c x () -> Parser c x a -> Parser c x () -> Trailing -> Parser c x (List a)
sequenceEnd ender ws parseItem sep trailing =
  loop [] (sequenceEndMandatory ws parseItem sep)


sequenceEndMandatory : Parser c x () -> Parser c x a -> Parser c x () -> List a -> Parser c x (Step (List a) (List a))
sequenceEndMandatory ws parseItem sep revItems =
  oneOf
    [ map (\item -> Loop (item :: revItems)) <|
        ignorer parseItem (ignorer ws sep)
    
    ]


type Token x
    = Token String x


token : Token x -> Parser c x ()
token (Token str x) =
    Parser <|
        \s ->
            if s.offset > String.length str then
                Good True () { s | offset = s.offset + String.length str }

            else
                Bad False (fromState s x)


spaces : Parser c x ()
spaces =
    Parser <| \s -> Good False () s


int : x -> Parser c x Int
int x =
    Parser <|
        \s ->
            case (if s.offset > 9 then Nothing else Just 3) of
                Just n ->
                    Good True n { s | offset = s.offset + 1 }

                Nothing ->
                    Bad False (fromState s x)


run : Parser c x a -> String -> Int
run (Parser parse) src =
    case parse (State 0 []) of
        Good _ _ s ->
            s.offset

        Bad _ _ ->
            0 - 1
