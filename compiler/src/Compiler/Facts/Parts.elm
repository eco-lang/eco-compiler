module Compiler.Facts.Parts exposing
    ( Name, nameOf, Stored
    , Part, SpecRows, Offers, Ask
    , Index, Forms, PartRow
    , Segment, SpecRow
    , nameE, memberHashE
    )

{-| The files in which a build leaves facts about its specializations and lambdas for the next one
(`Compiler.Facts.Assemble` makes them, `Compiler.GenerateMlir.Store` holds them).

The program is cut in _parts_: the specializations of an output unit are a part, with those of its module that were
inlined everywhere and dropped. There is one file for each part, named by a hash of its bytes, and one _index_, which names
the files of all parts. This module has what a part says (`Part`) and what the index says (`Index`); `Compiler.Facts.UnitFile` has the
format of the file of a part, and `Compiler.Facts.IndexFile` that of the index.

No file has a number of the build. A specialization is named by a hash of its symbol (`Name`), and a member of a lambda set
by its hash (`Compiler.Monomorphize.Solver.MemberNames`). Each file has tables of the strings, types and names in it, and all
else in the file refers to these by position. The tables are in the order in which the file first needs an entry. So a file's bytes
follow from what it says.

@docs Name, nameOf, Stored


# Parts

@docs Part, SpecRows, Offers, Ask


# The index

The file of the index is `Compiler.Facts.IndexFile`.

@docs Index, Forms, PartRow


# The rows of a part in the index

@docs Segment, SpecRow


# Pieces of both formats

@docs nameE, memberHashE

-}

import Bytes exposing (Bytes)
import Bytes.Encode as BE
import Compiler.Core.StableHash as StableHash
import Compiler.Monomorphize.Solver.SpecCodec as Codec


{-| The name of a specialization in every build: both lanes of the hash of its symbol.
-}
type alias Name =
    ( Int, Int )


{-| Returns the name that goes with a symbol.
-}
nameOf : String -> Name
nameOf symbol =
    StableHash.finishW (StableHash.stringW symbol StableHash.initW)


{-| A row of `Compiler.Facts.Rows` as it is in a file. The numbers in `blob` are positions in the lists, and these have
positions in the tables of the file. `lambdas` has the symbols of closures as strings, with an empty one for a closure that the
final program does not have, and `vars` is the number of type variables.
-}
type alias Stored =
    { rows : List Int
    , strings : List Int
    , specs : List Int
    , lambdas : List Int
    , vars : Int
    , blob : Bytes
    }


-- ====== PARTS ======


{-| The facts of a part.

  - `label` is the label of its output unit (`Compiler.GenerateMlir.Units.unitLabel`), and `unit` the key of the unit in the
    cache, or empty when it has no unit since all of its specializations were dropped.
  - `hoisted` is the number of constants in it that were moved out of functions.
  - `specs` are its specializations, by symbol. They are the first in `names`, in the same order.
  - `asks` has, for each other part that it reads, the names it reads there and a hash of their values.
  - `through` are those of other parts that code generation reads for it although it does not refer to them: they are in bodies of others that it
    copies.
  - `layouts` are the types whose layout the slices of the unit have in them, and `layoutsHash` is one hash of
    these layouts. `erasures` are all types that its nodes had before the representations were chosen, and those of nodes copied into them.
    `tested` are the types on the paths of its `case`s then. A type is a position in `rows`.
  - `members` are the members of lambda sets in those types, also as positions in `rows`, each with what it stands for if it
    is no lambda, as text (`Compiler.Facts.Rows.originText`), or an empty text.

-}
type alias Part =
    { label : String
    , unit : String
    , hoisted : Int
    , strings : List String
    , rows : List Codec.Row
    , names : List Name
    , specs : List SpecRows
    , asks : List Ask
    , through : List Int
    , layouts : List Int
    , layoutsHash : Name
    , erasures : List Int
    , tested : List Int
    , members : List ( Int, Int )
    }


{-| The facts of a specialization: its rows, a hash of what each step sees of it, the hash of its slice (or an empty string),
and the specializations it refers to: as the monomorphizer made it, once inlining is done, and in the final program. `stamped` are
those that its calls through a function value name in the final program, `copies` those whose body the inliner copied into it, and `called` those that it
keeps in the program once inlining is done through the lambdas it calls (`Compiler.MonoOpt.AbiCloning.calledHomes`). All of these are positions in `names`.

`adds`, `graph` and `chain` are the rows that the index has for the specialization too (`SpecRow`), with the tables of the part.

-}
type alias SpecRows =
    { symbol : String
    , source : Maybe Stored
    , inline : Maybe Stored
    , optimize : Maybe Stored
    , closures : Maybe Stored
    , emit : Maybe Stored
    , adds : Maybe Stored
    , graph : Maybe Stored
    , chain : Maybe Stored
    , offers : Offers
    , slice : String
    , before : List Int
    , inlined : List Int
    , final : List Int
    , stamped : List Int
    , copies : List Int
    , called : List Int
    }


{-| A hash of what each step sees of a specialization when it works on another one.
-}
type alias Offers =
    { source : Name
    , inline : Name
    , optimize : Name
    , emit : Name
    }


{-| The names that a part reads in another part, as positions in `names`, and a hash of their values.
-}
type alias Ask =
    { part : String
    , names : List Int
    , values : Name
    }


-- ====== THE INDEX ======


{-| What every build reads of the facts: the index, with the segments of the parts as bytes (`Compiler.Facts.IndexFile`).

  - `state` and `definitions` are the hashes of the state file and of the definitions file that the build wrote.
  - `buckets` has the number of output units of each module.
  - `blocked` has the hashes of the members of lambda sets that no call may be stamped with.
  - `homeTypes` has for each part, by its label, a hash of what the declared types of its functions leave open (`Compiler.IR.Mono.HomeType`).
  - `roots` are the names of the specializations that the program starts from. What is reached from these is in the program.
  - `forms` are the types that did not get the ordinary representation, and what they got.
  - `types` are the custom types before the representations were chosen, each by the hash of its layout key (`Compiler.Facts.Types.keysOf`), with a hash
    of what was chosen for it, in the order of the keys. `layouts` are the custom types after that, with a hash of what decides their layout.
  - `members` are the members of lambda sets that a part asks for, alone or with a fit, by hash and in order, each with what it stands for as a
    position in `origins`. A lambda has the empty text there.
  - `erased` are the types that are another one once wrappers are erased (`Compiler.Facts.Shapes.Erased`).
  - `parts` are the parts in the order of their units, and `rows` has for each of them, in that order, its segment: the rows of its specializations
    and what the part asks of the rest of the program (`IndexFile.encodeUnit`).

The tables of the types say what the build knew of the whole program, and do not depend on what the parts ask for. That of the members has what the
parts ask for: the monomorphizer of a build that reuses its state does not know the same members as that of a clean build.

The segment of a part is bytes here, and says nothing of another part but names. So a build that does not make a part again writes its segment as it is,
and reads of it only what it is asked for. Two indexes are not compared with `==`, which does not look into bytes: compare what `rows` says.

-}
type alias Index =
    { state : String
    , definitions : String
    , buckets : List ( String, Int )
    , blocked : List Int
    , homeTypes : List ( String, Name )
    , roots : List Name
    , forms : Forms
    , types : List ( Name, Name )
    , layouts : List ( Name, Name )
    , origins : List String
    , members : List ( Int, Int )
    , erased : List ( Name, Maybe Name )
    , parts : List PartRow
    , rows : List Bytes
    }


{-| The types that did not get the ordinary representation, as positions in `rows`, which with `strings` are tables of their own: those that were erased,
and those that got another form with the name of that form.
-}
type alias Forms =
    { strings : List String
    , rows : List Codec.Row
    , erased : List Int
    , nullable : List ( Int, String )
    , tagged : List ( Int, String )
    }


{-| A part in the index: its label, the hash that names its file, the key of its unit as the file has it (or an empty string for a part without a unit), the
sections of the state file that its specializations are in, with a hash of the records of each, how many specializations it has, the parts whose files
it reads, as positions in the parts of the index, and the hash of the graph part of its segment (`IndexFile.graphHash`).

The key of the unit is here so that a build which does not make the part again can take the unit from the fragment cache without reading the file of the
part.

-}
type alias PartRow =
    { label : String
    , file : String
    , unit : String
    , sections : List ( String, String )
    , specs : Int
    , asks : List Int
    , graph : String
    }


{-| The rows of the specializations of a part in the index, with the tables that they refer to by position.

  - `names` has first the names of its own specializations, in the order of `specs`, and then those of the others that its rows name.
  - `strings` and `rows` are the tables of the items. The first `made.strings` and `made.rows` of them are all that the `madeAs` items refer to.
  - `specs` are its specializations, in the order of their symbols.

-}
type alias Segment =
    { names : List Name
    , strings : List String
    , rows : List Codec.Row
    , made : { strings : Int, rows : Int }
    , specs : List SpecRow
    }


{-| A specialization in the index: its global (the home, as a unit names it, and the name), whether the final program has it, the rows that each build needs
of the whole program, and the specializations that it refers to in the final program, as positions in the names of its `Segment`. From these come the
users of each specialization.

  - `made` says that a step after the monomorphizer made it, `loops` that it is in a cycle of calls when the inliner runs. `madeAs` is then
    what the registry says of it (`Compiler.Facts.Rows.MadeRow`).
  - `counts` says that the number of units of its module is made from it, among others.
  - `arity` is one more than the number of its parameters in the final program, or 0 when that does not have it.
  - `shows` is what global optimization sees of its arity (`Compiler.MonoOpt.MemberArity.Facts`): 0 when it did not look at it, 1 or 2 when it shows none, and
    otherwise three more than the number of its parameters.
  - `decided` is a hash of what code generation decided for it with the help of others (`Compiler.Facts.Rows.Decided`), if that is anything.
  - `refs` are those that its final code refers to, in the order of their symbols, and `needs` the others that it kept in the program, in that order too.
  - `edges` are the specializations that its node refers to once inlining is done, with those that it keeps in the program then through the lambdas it
    calls, each once and in the order of their positions. A function in a cycle of these is not copied by code generation
    (`Compiler.MonoOpt.InlineRun.copyableBodies`). One that the final program does not have has none.
  - `holds` are the hashes of the members of lambda sets that its row of closures says something of (`Compiler.Facts.Rows.ClosuresRow`), in order. What
    the whole program says of such a member is made from the rows of all that hold it.

-}
type alias SpecRow =
    { home : String
    , name : String
    , live : Bool
    , made : Bool
    , loops : Bool
    , counts : Bool
    , arity : Int
    , shows : Int
    , decided : Maybe Name
    , adds : Maybe Stored
    , graph : Maybe Stored
    , chain : Maybe Stored
    , madeAs : Maybe Stored
    , refs : List Int
    , needs : List Int
    , edges : List Int
    , holds : List Int
    }


-- ====== PIECES ======


{-| Writes the hash of a member, which has 52 bits, as two numbers. `Codec.tok` reads none of more than 35 bits.
-}
memberHashE : Int -> BE.Encoder
memberHashE hash =
    BE.sequence [ Codec.u (hash // 67108864), Codec.u (modBy 67108864 hash) ]


{-| Writes a name in 13 bytes: the low 32 bits of each lane, then the high 20 bits of both.
-}
nameE : Name -> BE.Encoder
nameE ( a, b ) =
    let
        high : Int
        high =
            (a // 4294967296) * 1048576 + b // 4294967296
    in
    BE.sequence
        [ BE.unsignedInt32 Bytes.LE (modBy 4294967296 a)
        , BE.unsignedInt32 Bytes.LE (modBy 4294967296 b)
        , BE.unsignedInt32 Bytes.LE (modBy 4294967296 high)
        , BE.unsignedInt8 (high // 4294967296)
        ]