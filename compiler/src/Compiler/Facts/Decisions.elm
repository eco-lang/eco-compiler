module Compiler.Facts.Decisions exposing (Program, decide, Tables, tablesOf, decidedOf)

{-| Settles what code generation decides for a function with the help of others (`Compiler.Facts.Rows.Decided`), from the rows of the
functions (`Compiler.Facts.Rows.ChainRow`). It runs the same searches as code generation, each from its start, and never goes on from
what an earlier build decided.

A program here can be a piece of the whole one, if no row in it asks for a function outside: then what is decided for a function of the piece
is what the whole program would decide. A `$hashed` worker is asked for by those that call the function, so these have to be in the piece too.

@docs Program, decide, Tables, tablesOf, decidedOf

-}

import Array exposing (Array)
import Compiler.Config as Config
import Compiler.Facts.Rows as Rows
import Compiler.GenerateMlir.ConstThunksRun as ConstThunksRun
import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.HashedSpine as HashedSpine
import Compiler.GenerateMlir.HashedSpineRun as HashedSpineRun
import Compiler.GenerateMlir.ParamSplitRun as ParamSplitRun
import Compiler.GenerateMlir.SpecFacts as SpecFacts
import Compiler.GenerateMlir.StructReturnRun as StructReturnRun
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.MonoOpt.ListTemplate as ListTemplate
import Data.BitSet as BitSet exposing (BitSet)


{-| The functions of a program, by numbers of its own. `main` is never a constant thunk and need not be there.
-}
type alias Program =
    { main : Maybe Mono.SpecId
    , globals : Array Mono.Global
    , arities : Array (Maybe Int)
    , rows : Array (Maybe Rows.ChainRow)
    }


{-| Returns what is decided for each function, and `Nothing` where that is nothing.
-}
decide : Config.EcoConfig -> Program -> Array (Maybe Rows.Decided)
decide config program =
    let
        all : Reads.Loaded
        all =
            Reads.everything (Array.length program.rows)

        table : String -> (Rows.ChainRow -> Maybe a) -> Reads.SpecTable a
        table name field =
            Reads.fromAll all name (Array.map (Maybe.andThen field) program.rows)

        constructors : Reads.SpecTable Mono.CtorShape
        constructors =
            table "constructor" SpecFacts.shapeOf

        globals : Reads.SpecTable Mono.Global
        globals =
            Reads.fromAll all "global" (Array.map Just program.globals)

        thunks : BitSet
        thunks =
            ConstThunksRun.decide
                { globals = globals
                , arities = Reads.fromAll all "arity" program.arities
                , constants =
                    table "constant constructor"
                        (\row ->
                            if SpecFacts.isConstant row then
                                Just ()

                            else
                                Nothing
                        )
                , main = Maybe.withDefault (Array.length program.rows) program.main
                }
                (table "constant thunk" .thunk)

        tables : Tables
        tables =
            { structReturn = StructReturnRun.promoted config constructors (table "struct-return worker" .structReturn)
            , paramSplit = ParamSplitRun.promoted (table "parameter-split worker" .paramSplit)
            , thunks = \specId -> BitSet.member specId thunks
            , hashed = (HashedSpineRun.promote config constructors (table "hashed worker" .hashed)).promoted
            , listTemplates = ListTemplate.templates { globals = globals, stamps = table "callback stamp" .stamp, rows = table "list template" .listTemplate }
            }
    in
    Array.initialize (Array.length program.rows) (decidedOf tables)


{-| The tables of code generation that `Compiler.Facts.Rows.Decided` is taken from. `thunks` tells which are constant thunks.
-}
type alias Tables =
    { structReturn : Reads.SpecTable Ctx.SretInfo
    , paramSplit : Reads.SpecTable Ctx.PsplitInfo
    , thunks : Mono.SpecId -> Bool
    , hashed : Reads.SpecTable HashedSpine.Template
    , listTemplates : Reads.SpecTable ListTemplate.Info
    }


{-| Returns what tables say of a specialization, or `Nothing` when they say nothing.
-}
decidedOf : Tables -> Mono.SpecId -> Maybe Rows.Decided
decidedOf tables specId =
    let
        at : Reads.SpecTable a -> Maybe a
        at table =
            Reads.wholeAnswer (Reads.ofSpec specId table)

        decided : Rows.Decided
        decided =
            { structReturn = at tables.structReturn /= Nothing
            , paramSplit = Maybe.withDefault [] (Maybe.map (.paramPlans >> List.map ((/=) Nothing)) (at tables.paramSplit))
            , thunk = tables.thunks specId
            , hashed = at tables.hashed
            , listTemplate = at tables.listTemplates
            }
    in
    if decided.structReturn || decided.thunk || not (List.isEmpty decided.paramSplit) || decided.hashed /= Nothing || decided.listTemplate /= Nothing then
        Just decided

    else
        Nothing


{-| Returns the tables that hold what code generation decided for a function with the help of others.
-}
tablesOf : Ctx.Tables -> Tables
tablesOf tables =
    { structReturn = tables.structReturn
    , paramSplit = tables.paramSplit
    , thunks =
        \specId ->
            case Reads.wholeAnswer (Reads.ofSpec specId tables.constants) of
                Just (Ctx.ConstThunkRef _) ->
                    True

                _ ->
                    False
    , hashed = tables.hashed
    , listTemplates = tables.listTemplates
    }
