#!/usr/bin/env python3
"""Fails if a late pass can read another specialization past the tables of Compiler.IR.Mono.Reads, or drops their answer "not loaded".

A build may run a late pass on a part of the program. A pass that takes "not loaded" for "the program has no such thing" writes wrong
code without an error (plans/per-module-work-skipping.md, rule 3). The type Read has three answers, and the type checker finds the
sites that ask. What it cannot see is checked here, by reading the source:

  1. The graph. A module that is not listed below does not name MonoGraph or SpecializationRegistry, uses none of the functions of
     Reads for whole-program steps (fromAll and those after it, and those that say what is loaded), and imports no whole-program module, nor one outside these folders that
     has the graph (GRAPH_HELPERS has the exceptions, and NARROW_IMPORTS the names that a module may use of one that it may not import otherwise). The two of these functions that crash
     on what is not loaded have lists of their own (CRASHING), which also hold for the whole-program modules.
  2. Plain tables. Such a module has no BitSet, Kv, Dict by SpecId or Int, Array of Maybe, List of SpecIds or of pairs with one, function from SpecId, function to
     Maybe or Bool from text or a number, or name for one of these from another module, which could be a table by SpecId that
     answers "nothing" for what is not loaded. KEYED_OTHERWISE has the exceptions.
  3. The answers. In every module, a `case` on a Read names all three answers, has no branch for "anything else", and uses the Miss
     of NotLoaded. No answer is compared with ==. Only the modules in ANSWERING say Absent themselves.
  4. The notes. A function that asks, or calls one that does, in any module, returns no `Maybe ( .., state )` where the state holds the notes:
     on Nothing they would be lost. None returns a pair of a result and the notes (PAIRS), and the function given to Reads.andNotes uses the
     notes. No state is returned beside a Noted, where it would outlive a result that is not to be used. Reads.noNotes is
     only in the declarations that start a walk (STARTING). Whether something is missing is looked at only in SETTLES.
     Code generation takes no notes. Its modules (BEHIND_SLICE) read only by Reads.inSlice and Reads.lambdaInSlice, which crash on what
     the slice of the unit did not ask for, and no other module uses these two.
     Who says what is loaded. Only the modules in ASSEMBLING, which put a graph together, may claim that all of it is loaded, or a part.
     Any other module takes what the graph says.
  5. The rows. The type of the rows of a table has a Maybe only where ROW_MAYBES says what Nothing means. It must not
     mean that a part of the row is not loaded: such a row is not loaded either. A row with constructors is in ROW_CHOICES.

  6. The stored rows. The files of Compiler.Facts are read by a build with other numbers. So no type of their form (STORED) has a SpecId, the number of
     a closure or of a type variable, a source position, a type or a function, and the encoders of the rows (STORED_ROWS) do not write such a
     number with `int`. They write it with specE, lambdaE, memberE or typeE, which give it a stable name, and no position at all.

  7. The registry. The type of a specialization of the state file may not be read (Registry.Unfiled), and `reverseMapping` has Nothing for it as for one
     that does not exist. So a module after the monomorphizer asks Compiler.IR.Mono.Registry, which has an answer for each. Only the modules in
     MAKES_REGISTRY, which put entries into it, name `reverseMapping`.

Rules 1, 2 and 5 are for Compiler/MonoOpt, Compiler/GenerateMlir and Compiler/Pipeline, 3 and 4 for all of compiler/src.

What it does not find. Elm lets any value be left out, so only a type for passes that hides their state would close the first two:

  - a Miss that is used, but not noted: only turned into text, noted in a state that is then not returned, or lost through a `Maybe` around a
    record that has the notes one level deeper,
  - a helper that turns the three answers into something else first, a Bool or a type variable,
  - a table by symbol (`Dict String ..`): the passes have many tables by local name, which look the same,
  - a Bool or a number about the whole program among the settings of a pass,
  - a row whose maker leaves something out, or a maker that is told that more is loaded than is (the tests PartOfProgramTest and NotLoadedReadsTest
    run the makers and the passes on parts of programs),
  - an entry that a pass keeps for itself from a state with something missing, unless it uses Reads.keepWhole.

  check-whole-program-reads.py ROOT              the check; exit 0 iff there is no error
  check-whole-program-reads.py ROOT --self-test  plants one fault of each kind in the sources (in memory) and requires that it is found
"""
import functools
import glob
import os
import re
import sys

READS = "Compiler.IR.Mono.Reads"
SCOPE = ("Compiler.MonoOpt.", "Compiler.GenerateMlir.", "Compiler.Pipeline.")
# The modules after the monomorphizer that name `reverseMapping` (rule 7): each writes entries of specializations that it makes, or puts a graph together.
MAKES_REGISTRY = {
    "Compiler.IR.Mono", "Compiler.IR.Mono.Registry",
    "Compiler.IR.Mono.Reads",  # hands it on as it is when everything is filed
    "Compiler.MonoOpt.GlobalOptimize", "Compiler.MonoOpt.CafHoistRun", "Compiler.MonoOpt.LambdaHomeRun", "Compiler.MonoOpt.AbiCloningRun",
    "Compiler.MonoOpt.EraseWrappersRun",  # erases the types that are filed
    "Compiler.Facts.PartialRun", "Compiler.Facts.Gather",
    "Compiler.Facts.Assemble",  # the specializations that later steps made
}

WHOLE_ONLY = ["fromAll", "fromSome", "setFromAll", "loadedOnly", "setLoadedOnly", "setNoneLoaded", "countAll", "wholeRows", "membersFromAll", "membersMade",
              "membersLoadedOnly", "membersNoneLoaded", "globalsFromAll", "globalsLoadedOnly", "lambdasFromAll", "lambdasLoadedOnly", "everythingLoaded", "wholeAnswer",
              "Loaded", "loadedOf", "partOf", "everything", "onlySpecs", "wholeOnly", "completeRows", "fromRegistry", "candidatesOf", "setFromRegistry",
              # Beside the rows of an earlier build (Compiler.Facts.GivenRows): what is loaded of the tables and of the nodes, and a table with the rows of both.
              "fromMixed", "tablesOf", "nodesOf"]

# These two crash on what is not loaded, so a build that skips work must never come to them. everythingLoaded is for the modules that
# run a pass on every node of a whole program, wholeAnswer for the counts of a report and for the decisions that are made from a row
# for each specialization. A build that skips work makes these too, with the rows that did not change taken from an earlier build, so
# a row that is not loaded is an error there. No other module may use the two, listed or not.
CRASHING = {
    "everythingLoaded": {
        "Compiler.Facts.Gather",
        "Compiler.GenerateMlir.Backend",
        "Compiler.MonoOpt.AbiCloningRun",
        "Compiler.MonoOpt.CafDedupeRun",
        "Compiler.MonoOpt.CafHoistRun",
        "Compiler.MonoOpt.CseRun",
        "Compiler.MonoOpt.EraseWrappersRun",
        "Compiler.MonoOpt.GlobalOptimize",
        "Compiler.MonoOpt.InlineRun",
        "Compiler.MonoOpt.KnownCtorRun",
        "Compiler.MonoOpt.LambdaHomeRun",
        "Compiler.Pipeline.StageDump",
    },
    "wholeAnswer": {
        "Compiler.MonoOpt.CseCensus",
        "Compiler.MonoOpt.GenCallCensus",
        "Compiler.Facts.Decisions",
        "Compiler.GenerateMlir.ConstThunksRun",
        "Compiler.GenerateMlir.HashedSpineRun",
        "Compiler.GenerateMlir.StructReturnRun",
    },
}

# Steps that go over the whole program: they make the tables, or run a pass on each node in turn, or count for a report.
WHOLE_PROGRAM = {
    "Compiler.Facts.Decisions",
    "Compiler.Facts.Gather",
    # The one place where the table of a whole-program step is made from nodes or from the rows of an earlier build. It says nothing itself about what is
    # loaded: that comes from the graph, and beside a part of the program from the sets that the partial run gives with the rows.
    "Compiler.Facts.GivenRows",
    # The partial run puts the graph of a round together and runs the whole-program steps on it. It only looks at what was missed.
    "Compiler.Facts.PartialRun",
    "Compiler.GenerateMlir.Backend",
    "Compiler.GenerateMlir.ConstThunksRun",
    "Compiler.GenerateMlir.HashedSpineRun",
    "Compiler.GenerateMlir.NamesDump",
    "Compiler.GenerateMlir.ParamSplitRun",
    "Compiler.GenerateMlir.StructReturnRun",
    "Compiler.GenerateMlir.TablesRun",
    "Compiler.GenerateMlir.UnitsRun",
    "Compiler.MonoOpt.AbiCloningRun",
    # Borrow inference is off by default, and works over the whole program. A build with it on does all of the work
    # (Config.BorrowConfig), so it never meets a part of a program.
    "Compiler.MonoOpt.Borrow",
    "Compiler.MonoOpt.Borrow.Constrain",
    "Compiler.MonoOpt.Borrow.Lifetime",
    "Compiler.MonoOpt.Borrow.LssFacts",
    "Compiler.MonoOpt.Borrow.Sig",
    "Compiler.MonoOpt.Borrow.Solve",
    "Compiler.MonoOpt.CafCensus",
    "Compiler.MonoOpt.CafDedupeRun",
    "Compiler.MonoOpt.CafHoistRun",
    "Compiler.MonoOpt.CseCensus",
    "Compiler.MonoOpt.CsePurityRun",
    "Compiler.MonoOpt.CseRun",
    "Compiler.MonoOpt.EachNode",
    "Compiler.MonoOpt.EraseWrappersRun",
    "Compiler.MonoOpt.GenCallCensus",
    "Compiler.MonoOpt.GlobalOptimize",
    "Compiler.MonoOpt.InlineRun",
    "Compiler.MonoOpt.InlineCensus",
    "Compiler.MonoOpt.KnownCtorRun",
    "Compiler.MonoOpt.LambdaHomeRun",
    "Compiler.MonoOpt.ListCombinatorsRun",
    "Compiler.MonoOpt.ListTemplateRun",
    "Compiler.MonoOpt.MemberArityRun",
    "Compiler.MonoOpt.Representation",
    "Compiler.Pipeline.StageDump",
    "Compiler.Pipeline.Steps",
}

# Who may say what is loaded of a graph: only the modules that put one together. Everyone else hands on what the graph says
# (Reads.loadedOf), so that a part of a program is never taken for all of it. Reads.onlySpecs is for tests, and so is Reads.everything but in
# Compiler.Facts.Decisions: that has no graph, only rows, and its caller makes a program of them that asks for nothing outside.
ASSEMBLING = {
    "Compiler.Facts.Decisions",
    # The partial run makes the graph of a round from the nodes that it has, and says which rows of the earlier build were read (GivenRows.Beside).
    "Compiler.Facts.PartialRun",
    "Compiler.IR.Mono.Reads",
    "Compiler.Monomorphize.Solver.Monomorphize",
    # The nodes that stay in the state file are not loaded (SpecState.leftBy), and are when a run has read them (readInto, withAll).
    "Compiler.Monomorphize.Solver.SpecState",
    "Compiler.Monomorphize.Subst.Monomorphize",
}
CLAIMS = re.compile(r"\b(?:Loaded\.(?:everything|only|nodesOnly)|Reads\.(?:everything|onlySpecs)|GivenRows\.Beside)\b")

# Late passes that still read the graph or plain tables. All are converted; no module may be added.
NOT_CONVERTED = set()

# Modules behind the slice guarantee: they make the code of a unit after its slice (Slices) has asked for everything that they read,
# so they take no notes, and a read that the slice did not ask for crashes (CGEN_124; test.loopCheck 512 shows that there is none).
# They read only by the functions of SLICE_READS, which no other module may use. The other rules hold for them as for any pass.
BEHIND_SLICE = {
    "Compiler.GenerateMlir.BytesFusion.Reify",
    "Compiler.GenerateMlir.Context",
    "Compiler.GenerateMlir.Expr",
    "Compiler.GenerateMlir.Functions",
    "Compiler.GenerateMlir.HashedSpine",
    "Compiler.GenerateMlir.TailRec",
}
SLICE_READS = {"inSlice", "lambdaInSlice"}

# What the check of that uses, by the modules that may.
GUARD_ONLY = {
    "onlyAsked": {"Compiler.GenerateMlir.Backend", "Compiler.GenerateMlir.Context"},
    "lambdasOnlyAsked": {"Compiler.GenerateMlir.Context"},
    "noAsks": {"Compiler.GenerateMlir.Backend", "Compiler.GenerateMlir.Slices"},
    "withAsks": {"Compiler.GenerateMlir.Slices"},
}

# Who may look at whether something is missing, by function. Any other module can only pass a Noted on.
SETTLES = {
    # InlineRun: the check of the fixpoint, which counts a node with something missing as not settled.
    # Backend (unitSliceStep): beside the rows of an earlier build the slices of a unit may miss a row of another part. Then nothing of the unit is made, and
    # what is missing goes to the partial run, which reads it and generates again (PartialRun.generating).
    "outcome": {"Compiler.MonoOpt.InlineRun", "Compiler.GenerateMlir.Backend"},
    "Whole": {"Compiler.MonoOpt.InlineRun", "Compiler.GenerateMlir.Backend"},
    "ToLoad": {"Compiler.MonoOpt.InlineRun", "Compiler.GenerateMlir.Backend"},
    "toLoad": {"Compiler.GenerateMlir.Slices"},  # a slice is asked for again until nothing is missing
    # Beside the rows of an earlier build a step on each node keeps the node as it was when something is missing, and writes that down in the graph
    # (Reads.withMissed). Only the modules that run such a step on every node settle, and only the partial run reads what was written down.
    "settled": {"Compiler.MonoOpt.AbiCloningRun", "Compiler.MonoOpt.CafHoistRun", "Compiler.MonoOpt.EachNode"},
    "settledWith": {"Compiler.MonoOpt.InlineRun"},
    "withMissed": {"Compiler.MonoOpt.AbiCloningRun", "Compiler.MonoOpt.CafHoistRun", "Compiler.MonoOpt.EachNode", "Compiler.MonoOpt.InlineRun"},
    "missedOf": {"Compiler.Facts.PartialRun"},
}

# Top-level declarations with a table whose keys are not specializations, or are only the pass's own.
KEYED_OTHERWISE = {
    ("Compiler.MonoOpt.InlineSimplify", "LoopifyInfo"),  # by position of the parameter
    ("Compiler.MonoOpt.EraseWrappers", "EraseMemo"),  # by type, for one run over the nodes
    ("Compiler.MonoOpt.MemberArity", "ParamCounts"),  # a set of numbers of parameters
    ("Compiler.MonoOpt.LambdaHome", "areDescribed"),  # sets of type variables
    ("Compiler.MonoOpt.Instances", "Sorted"),  # by member, the closures of one node
    ("Compiler.MonoOpt.Instances", "FpCtx"),  # by lambda id, those met in one closure
    ("Compiler.MonoOpt.AbiCloning", "AbiCloningStats"),  # counts for the report
    ("Compiler.MonoOpt.AbiCloning", "GivenKinds"),  # the closure kinds that the pass itself has given out
    ("Compiler.MonoOpt.AbiCloning", "bumpDict"),  # counts for the report
    ("Compiler.GenerateMlir.Context", "TypeRegistry"),  # by TypeId
    ("Compiler.GenerateMlir.TypeTable", "generateTypeTable"),  # by TypeId
    ("Compiler.GenerateMlir.Slices", "Memo"),  # by type, and by SpecId the entries it has made itself, only those that nothing was missing for
    ("Compiler.GenerateMlir.Slices", "digestWith"),  # by type
    ("Compiler.GenerateMlir.Slices", "St"),  # the specs that one walk has met
    ("Compiler.GenerateMlir.Slices", "closure"),  # the same
    ("Compiler.GenerateMlir.Slices", "Closure"),  # reached: the same, handed out as what the unit asks for
    ("Compiler.GenerateMlir.Slices", "SpecSlice"),  # reached
    ("Compiler.GenerateMlir.Slices", "UnitSlices"),  # reached
    ("Compiler.GenerateMlir.Slices", "unitSlices"),  # reached
    # Code generation: by the number of the shared branch of a case, or by the field.
    ("Compiler.GenerateMlir.Expr", "generateDeciderWithJumps"),
    ("Compiler.GenerateMlir.Expr", "generateLeafWithJumps"),
    ("Compiler.GenerateMlir.Expr", "generateChainWithJumps"),
    ("Compiler.GenerateMlir.Expr", "generateChainForBoolADTWithJumps"),
    ("Compiler.GenerateMlir.Expr", "generateChainGeneralWithJumps"),
    ("Compiler.GenerateMlir.Expr", "generateFanOutWithJumps"),
    ("Compiler.GenerateMlir.Expr", "generateRecordUpdate"),
    ("Compiler.GenerateMlir.Expr", "pairsToSparseArray"),
    ("Compiler.GenerateMlir.TailRec", "compileCaseStep"),
    ("Compiler.GenerateMlir.TailRec", "compileCaseDeciderStep"),
    ("Compiler.GenerateMlir.TailRec", "compileCaseLeafStep"),
    ("Compiler.GenerateMlir.TailRec", "compileCaseChainStep"),
    ("Compiler.GenerateMlir.TailRec", "compileCaseFanOutStep"),
    ("Compiler.GenerateMlir.TailRec", "pairsToSparseArray"),
    ("Compiler.GenerateMlir.Expr", "splitNeedsMet"),  # given by the solve of ParamSplitRun, and in Expr from a table by inSlice
    ("Compiler.GenerateMlir.HashedSpine", "Row"),  # what the node itself asks for
    ("Compiler.GenerateMlir.HashedSpine", "rowOf"),
    ("Compiler.MonoOpt.RepresentationChoice", "Facts"),  # what the node itself says
    ("Compiler.MonoOpt.AbiCloning", "PapMatches"),  # those that fit, of candidates that are all loaded
    # Before the monomorphizer: by module, type variable or lambda of the source, never by specialization.
    ("Compiler.Pipeline.Bodies", "Program"),  # bodies, by module. Nothing: its bodies cannot be read, and the caller decodes the whole program
    # Four: Engine.Without and Engine.DecodedBodies, whose tables are by lambda and type variable of the source, and the two that are made for them, the places and the free locals
    # by the number of a lambda. None there: the lambda's module is decoded, and the solver's own table has the lambda.
    ("Compiler.Pipeline.Bodies", "solverInput"),
    ("Compiler.Pipeline.Bodies", "More"),  # classes, by type variable of the modules just decoded. None: the variable has no class
}

# How many such tables each of these types has, and how many such places a function of NARROW_IMPORTS's modules has. A new one is a new table, to be looked at like any other.
KEYED_FIELDS = {
    ("Compiler.GenerateMlir.Context", "TypeRegistry"): 4,
    ("Compiler.GenerateMlir.HashedSpine", "Row"): 1,
    ("Compiler.GenerateMlir.Slices", "Memo"): 6,
    ("Compiler.GenerateMlir.Slices", "St"): 1,
    ("Compiler.GenerateMlir.Slices", "Closure"): 1,
    ("Compiler.GenerateMlir.Slices", "SpecSlice"): 1,
    ("Compiler.GenerateMlir.Slices", "UnitSlices"): 1,
    ("Compiler.MonoOpt.AbiCloning", "AbiCloningStats"): 4,
    ("Compiler.MonoOpt.AbiCloning", "GivenKinds"): 2,
    ("Compiler.MonoOpt.AbiCloning", "PapMatches"): 1,
    ("Compiler.MonoOpt.EraseWrappers", "EraseMemo"): 1,
    ("Compiler.MonoOpt.InlineSimplify", "LoopifyInfo"): 1,
    ("Compiler.MonoOpt.Instances", "Sorted"): 1,
    ("Compiler.MonoOpt.Instances", "FpCtx"): 1,
    ("Compiler.MonoOpt.MemberArity", "ParamCounts"): 1,
    ("Compiler.Pipeline.Bodies", "Program"): 1,
    ("Compiler.Pipeline.Bodies", "More"): 1,
    ("Compiler.Pipeline.Bodies", "solverInput"): 4,
}

# Rows that are no record but a type with several constructors. One of them could stand for "not loaded"; none of these does.
ROW_CHOICES = {
    ("Compiler.IR.Mono", "Global"),
    ("Compiler.IR.Mono", "MonoType"),
    ("Compiler.IR.Mono", "MonoExpr"),
    ("Compiler.IR.Mono", "MemberOrigin"),
    ("Compiler.IR.Mono", "HomeType"),
    ("Compiler.IR.Mono", "CallbackStamp"),
    ("Compiler.GenerateMlir.ConstThunks", "Ask"),  # what the node asks of others, not what they answer
    ("Compiler.GenerateMlir.Context", "Arity0Ref"),
    ("Compiler.MonoOpt.MemberArity", "MemberArity"),  # its Unknown is for what the whole program does not say
}

# Modules outside the three folders that have the graph or the registry in them and that a pass may import all the same.
GRAPH_HELPERS = {
    READS,  # loadedOf counts the nodes
    "Compiler.IR.Mono",  # defines them
    "Compiler.IR.Mono.Registry",
    "Compiler.IR.Mono.StableNames",  # names from a hash or an entry
    "Compiler.Monomorphize.LambdaFacts",  # LambdaHome: the body of a node
    "Compiler.Monomorphize.RepresentationMeets",  # RepresentationChoice: what is known of the types of the program
    "Compiler.Monomorphize.Shuffle",  # Lambdas: the order of the test setting permutePicks
    "Compiler.Monomorphize.Solver.SpecState",  # KeptOutput: when the state of an earlier build may be used
}

# A module that works on a part of the program and needs a few names of a module that has the graph or a whole-program step. It may use these names of it
# and no others, and is no whole-program module: all other rules hold for it.
NARROW_IMPORTS = {
    # It runs the passes before the monomorphizer on the modules that are decoded, and gives the solver what it has of the others. There are no
    # specializations yet.
    "Compiler.Pipeline.Bodies": {
        "Compiler.Pipeline.Steps": {"PreMono", "PreMonoWithout", "Known", "knownOf", "preMonoMore", "preMonoWithout"},
        "Compiler.Monomorphize.Solver.Engine": {"Without", "DecodedBodies"},
    },
}

# Passes that say themselves that the program has no such thing. Who reads rows from a file must not: a row that the file lacks is
# not loaded.
ANSWERING = {
    "Compiler.GenerateMlir.HashedSpineRun",
    "Compiler.GenerateMlir.ParamSplitRun",
    "Compiler.GenerateMlir.StructReturnRun",
    # The tables of code generation in a build that makes a part of the program. Of a specialization of its own it has the facts, and what they lack
    # is not there. Of another one it says so only where the build says that it knows all of it (`Others.known`); else the answer is "not loaded".
    "Compiler.GenerateMlir.TablesRun",
    "Compiler.MonoOpt.AbiCloning",
    "Compiler.MonoOpt.CafHoist",
    "Compiler.MonoOpt.CallStaging",
    "Compiler.MonoOpt.Cse",
    "Compiler.MonoOpt.CsePurity",
    "Compiler.MonoOpt.EraseWrappers",
    "Compiler.MonoOpt.InlineRun",
    "Compiler.MonoOpt.InlineSimplify",
    "Compiler.MonoOpt.KnownCtorCase",
    "Compiler.MonoOpt.LambdaHome",
    "Compiler.MonoOpt.ListTemplate",
    "Compiler.MonoOpt.MemberArity",
    "Compiler.MonoOpt.MemberArityRun",
}

# The declarations that may start without notes, by module.
STARTING = {
    "Compiler.GenerateMlir.Slices": {"entryRow", "inlineOf", "layoutHash", "linkWalk", "nodeDigest", "shallowOf", "unitSlices"},
    "Compiler.MonoOpt.AbiCloning": {"listCallback", "stampNode", "startState"},
    "Compiler.MonoOpt.CafDedupe": {"redirect"},
    "Compiler.MonoOpt.CafHoist": {"hoistNode"},
    "Compiler.MonoOpt.CallStaging": {"annotateNode"},
    "Compiler.MonoOpt.Cse": {"rewriteBodyWith", "rewriteNode"},
    "Compiler.MonoOpt.EraseWrappers": {"rewriteNode", "startState"},
    "Compiler.MonoOpt.InlineSimplify": {"optimizeNode", "startCtx"},
    "Compiler.MonoOpt.Instances": {"factsOfNode", "fingerprintState", "joinGroup"},
    "Compiler.MonoOpt.KnownCtorCase": {"candidates", "rewriteNode"},
    "Compiler.MonoOpt.LambdaHome": {"addClosure"},
    "Compiler.MonoOpt.WrapCallables": {"redirect", "wrapNode"},
}

# The Maybes in the rows of tables, by module, type and field, with what Nothing means.
ROW_MAYBES = {
    ("Compiler.GenerateMlir.Context", "SretInfo", "ctor"),  # the results are the fields of a tuple
    ("Compiler.GenerateMlir.Context", "PsplitInfo", "paramPlans"),  # the parameter is passed as it is
    ("Compiler.GenerateMlir.HashedSpine", "Row", "eligible"),  # the node cannot get a worker
    ("Compiler.GenerateMlir.ParamSplit", "Row", ""),  # the parameter cannot be split
    ("Compiler.IR.Mono", "CallbackStamp", ""),  # the closure is not the body of a specialization
    ("Compiler.MonoOpt.AbiCloning", "List (Maybe Int)", ""),  # a closure without a member
    ("Compiler.MonoOpt.CallStaging", "Callee", "rootArity"),  # what the node itself does not show
    ("Compiler.MonoOpt.CallStaging", "Callee", "bodyArities"),
    ("Compiler.MonoOpt.InlineSimplify", "List ( Name, Mono.MonoType ), MonoExpr, ( Bool, Maybe Int )", ""),  # the closure has no member
    ("Compiler.MonoOpt.InlineSimplify", "Summary", "inline"),  # the node has no body that can be copied
    ("Compiler.MonoOpt.InlineSimplify", "Summary", "loopify"),
    ("Compiler.MonoOpt.Instances", "MemberInfo", "blockedBy"),  # blocked by its key and not by a closure, or not blocked
    ("Compiler.MonoOpt.ListTemplate", "Info", "callee"),  # nothing says which code the callback is; a template whose callback needs a row that is not loaded is not loaded
}

# Where a state beside a Noted is right: a memo that has only what nothing was missing for.
NOTED_BESIDE = {("Compiler.GenerateMlir.Slices", d) for d in ("unitSlices", "nodeDigest", "entryRow", "linkWalk", "asksUntilWhole")}

# Where a pair of a result and the notes is right. Everywhere else a function that asks returns a Noted, whose notes cannot be
# left out by a pattern.
PAIRS = {
    ("Compiler.MonoOpt.CallStaging", "Rewritten"),
    ("Compiler.MonoOpt.WrapCallables", "redirect"),  # Traverse.traverseExpr hands a state on
}


@functools.lru_cache(maxsize=None)
def strip(text):
    """The source without comments and strings, with every line in its place."""
    out, i, depth = [], 0, 0
    while i < len(text):
        two = text[i:i + 2]
        if two == "{-":
            depth, i = depth + 1, i + 2
        elif depth:
            if two == "-}":
                depth, i = depth - 1, i + 2
            else:
                out.append("\n" if text[i] == "\n" else "")
                i += 1
        elif two == "--":
            while i < len(text) and text[i] != "\n":
                i += 1
        elif text[i] == '"':
            quote = '"""' if text[i:i + 3] == '"""' else '"'
            i += len(quote)
            while i < len(text) and text[i:i + len(quote)] != quote:
                out.append("\n" if text[i] == "\n" else "")
                i += 2 if text[i] == "\\" else 1
            i += len(quote)
            out.append('""')
        elif re.match(r"'(\\u\{\w+\}|\\?.)'", text[i:i + 12]):
            i += re.match(r"'(\\u\{\w+\}|\\?.)'", text[i:i + 12]).end()
            out.append("' '")
        else:
            out.append(text[i])
            i += 1
    return "".join(out)


@functools.lru_cache(maxsize=None)
def declarations(lines):
    """(name, first line, end) of each top-level declaration, its annotation included."""
    found = []
    for n, line in enumerate(lines):
        m = re.match(r"(?:type alias |type |port )?(\w+)", line)
        if m and not re.match(r"(module|import|effect|port module)\b", line):
            if not found or found[-1][0] != m[1]:
                found.append([m[1], n, None])
    for a, b in zip(found, found[1:] + [[None, len(lines), None]]):
        a[2] = b[1]
    return found


def indent(line):
    return len(line) - len(line.lstrip())


@functools.lru_cache(maxsize=None)
def cases(lines):
    """For each `case`: its line and its branches as (line, pattern, body)."""
    return list(each_case(lines))


def each_case(lines):
    for n, line in enumerate(lines):
        if not re.search(r"\bof\s*$", line):
            continue
        first = next((k for k in range(n + 1, len(lines)) if lines[k].strip()), None)
        if first is None:
            continue
        at, heads, end = indent(lines[first]), [], first
        while end < len(lines) and (not lines[end].strip() or indent(lines[end]) >= at):
            if lines[end].strip() and indent(lines[end]) == at:
                heads.append(end)
            end += 1
        yield n, [
            (h, *(p.strip() for p in ("\n".join(lines[h:e]) + " ").split("->", 1)))
            for h, e in zip(heads, heads[1:] + [end]) if "->" in "\n".join(lines[h:e])
        ]


def maybe_with(text, state):
    """Whether a type `Maybe ( .. )` in the text has the state in the parentheses."""
    for m in re.finditer(r"\bMaybe\s*\(", text):
        depth, k = 1, m.end()
        while k < len(text) and depth:
            depth += {"(": 1, ")": -1}.get(text[k], 0)
            k += 1
        if re.search(rf"\b{state}\b", text[m.end():k]):
            return True
    return False


GRAPH = re.compile(r"\b(MonoGraph|SpecializationRegistry|reverseMapping)\b")
PLAIN = re.compile(
    r"\bBitSet\b|\bKv\s+\(?\w|\b(Dict|Set)\s+\(?(Mono\.)?(Int|SpecId)\b|\bArray\s*\(\s*Maybe\b"
    r"|\bList\s*\(\s*(Mono\.)?SpecId\s*,|\bList\s+(Mono\.)?SpecId\s*->|[{,]\s*\w+\s*:\s*List\s+(Mono\.)?SpecId\b"
    r"|(\(|[{,]\s*\w+\s*:)\s*(Mono\.)?SpecId\s*->|(\(|[{,]\s*\w+\s*:)\s*(String|Name|Int)\s*->\s*(Maybe|Bool)\b")
ASKS = re.compile(r"\bReads\.(ofSpec|has|ofMember|ofGlobal|ofAccessor|ofLambda)\b")
TABLE = re.compile(r"\bReads\.(?:Spec|Member|Global|Lambda)Table\s+(\(|[\w.]+)")


@functools.lru_cache(maxsize=None)
def imports(code):
    """The modules that the code imports, by the name it uses for each."""
    return {alias or m: m for m, alias in re.findall(r"(?m)^import ([\w.]+)(?: as (\w+))?", code)}


@functools.lru_cache(maxsize=None)
def exposed(code):
    """The types that the code uses without the name of their module, with that module."""
    return {
        name: m for m, names in re.findall(r"(?m)^import ([\w.]+)(?: as \w+)? exposing \((.*)\)$", code) for name in re.findall(r"\b[A-Z]\w*", names)
    }


@functools.lru_cache(maxsize=None)
def types_of(code):
    """The type declarations, as (name, text)."""
    lines = tuple(code.split("\n"))
    return [(name, "\n".join(lines[a:b])) for name, a, b in declarations(lines) if re.match(r"type\b", lines[a])]


def group(text, start):
    """The text from after the parenthesis before start to the one that closes it."""
    depth, k = 1, start
    while k < len(text) and depth:
        depth += {"(": 1, ")": -1}.get(text[k], 0)
        k += 1
    return text[start:k - 1]


@functools.lru_cache(maxsize=None)
def words_of(code):
    """The declarations of a module that is no type, as (name, whether it asks, the names it uses)."""
    lines = tuple(code.split("\n"))
    return [
        (name, bool(ASKS.search(text)), set(re.findall(r"(?<![\w.])(?:[A-Z]\w*\.)?[a-z]\w*", text)))
        for name, a, b in declarations(lines) for text in ["\n".join(lines[a:b])] if not re.match(r"type\b", text)
    ]


def askers(codes):
    """The declarations of all modules that ask, or use one that does, as (module, name). Only those of modules that import Reads."""
    uses, asks = {}, set()
    for m, code in codes.items():
        if m == READS or READS not in imports(code).values():
            continue
        named = imports(code)
        own = {name for name, _, _ in words_of(code)}
        for name, direct, words in words_of(code):
            if direct:
                asks.add((m, name))
            uses[m, name] = {
                (named.get(w.split(".")[0]), w.split(".")[1]) if "." in w else (m, w) for w in words if "." in w or w in own
            }
    while True:
        more = {d for d, used in uses.items() if d not in asks and used & asks}
        if not more:
            return asks
        asks |= more


STORED, STORED_ROWS = ("Compiler.Facts.Parts", "Compiler.Facts.Places", "Compiler.Facts.UnitFile", "Compiler.Facts.IndexFile"), "Compiler.Facts.Rows"
BUILD_ONLY = re.compile(r"\b(SpecId|LambdaId|MVarId|SrcLambdaId|Region|MonoType|MonoExpr|MonoNode|MonoGraph)\b|->")
NUMBERED = re.compile(r"\bint\s+\(?\s*(?:\w+\.)*(\w*[sS]pecId|\w*[uU]id|callee|member|lambdaId|topLevelSpec|spec|target|region)\b(?!\.)|\blst int (?:\w+\.)*(?:calls|refs|members|specs)\b")


def stored_errors(sources, codes):
    """Rule 6."""
    errors = []
    for module in STORED + (STORED_ROWS,):
        code = codes[module]
        for name, text in types_of(code):
            what = BUILD_ONLY.search(text) if module in STORED else re.search(r"\bRegion\b|->", text)
            if what:
                errors.append(f"{module}:{code[:code.index(text)].count(chr(10)) + 1}: {name} is stored, and has {what[0]}, which only this build understands")
    for module in STORED:
        if re.search(r"(?m)^import Compiler\.(IR|Core\.Annotation|Core\.TypeIds)\b", codes[module]):
            errors.append(f"{module}:1: the form of the files imports the program of this build")
    for n, line in enumerate(codes[STORED_ROWS].split("\n")):
        if NUMBERED.search(line):
            errors.append(f"{STORED_ROWS}:{n + 1}: a number of this build is written; write its stable name (specE, lambdaE, memberE, typeE)")
    return errors


def check(sources, whole=WHOLE_PROGRAM, open_=NOT_CONVERTED, keyed=KEYED_OTHERWISE):
    errors, used, keyed_used, rows_used, choices_used, started, narrow_used = [], set(), set(), set(), set(), set(), set()
    codes = {module: strip(raw) for module, raw in sources.items()}
    helpers = {
        m for m, c in codes.items()
        if not m.startswith(SCOPE) and m not in GRAPH_HELPERS and (GRAPH.search(c) or any(x in whole for x in imports(c).values()))
    }
    plain = {(m, name) for m, c in codes.items() for name, text in types_of(c) if text.startswith("type alias") and PLAIN.search(text)}
    asking = askers(codes)
    errors += stored_errors(sources, codes)
    for module, raw in sorted(sources.items()):
        lines = tuple(strip(raw).split("\n"))
        code = "\n".join(lines)

        def fail(n, what):
            errors.append(f"{module}:{n + 1}: {what}")

        if module == READS:
            head = code[:code.index("\nimport")]
            if re.findall(r"(\w+)\(\.\.\)", head) != ["Read", "Asked", "Outcome"]:
                fail(0, "only the constructors of Read, Asked and Outcome may be exposed")
            continue
        imported = re.search(rf"(?m)^import {re.escape(READS)}\b(.*)$", code)
        if imported and imported[1].strip() != "as Reads":
            fail(code[:imported.start()].count("\n"), "import it `as Reads`, with nothing exposed: this script looks for the qualified names")

        # 7
        if module not in MAKES_REGISTRY and not module.startswith("Compiler.Monomorphize."):
            for n, line in enumerate(lines):
                if re.search(r"\breverseMapping\b", line):
                    fail(n, "ask Compiler.IR.Mono.Registry: reverseMapping has Nothing for a type that is not filed too (MAKES_REGISTRY)")

        # 1 and 2
        found = []
        for n, line in enumerate(lines):
            if module not in ASSEMBLING and CLAIMS.search(line):
                fail(n, "only the modules in ASSEMBLING may say what is loaded; hand on what the graph says (Reads.loadedOf)")
            for name in re.findall(r"\bReads\.(\w+)", line):
                if module not in CRASHING.get(name, {module}):
                    fail(n, f"Reads.{name} crashes on what is not loaded, and CRASHING does not have this module")
                elif module in BEHIND_SLICE and re.match(r"[a-z]", name) and name not in SLICE_READS and module not in GUARD_ONLY.get(name, ()):
                    fail(n, f"Reads.{name}: this module is behind the slice guarantee, and reads only by {' and '.join(sorted(SLICE_READS))}")
                elif name in SLICE_READS and module not in BEHIND_SLICE:
                    fail(n, f"Reads.{name} is for the modules behind the slice guarantee (BEHIND_SLICE)")
                elif module not in GUARD_ONLY.get(name, {module}):
                    fail(n, f"Reads.{name} is for the check of the slice guarantee (GUARD_ONLY)")
                elif module not in SETTLES.get(name, {module}):
                    fail(n, f"Reads.{name}: only the modules in SETTLES may look at whether something is missing")
                elif name in WHOLE_ONLY:
                    found.append((n, f"Reads.{name} is for whole-program steps"))
            if module.startswith(SCOPE):
                for name in GRAPH.findall(line):
                    found.append((n, f"{name}: a pass that works on one specialization must not see the whole program"))
                m = re.match(r"import ([\w.]+)", line)
                if m and m[1] in NARROW_IMPORTS.get(module, {}):
                    may, name_of = NARROW_IMPORTS[module][m[1]], re.fullmatch(r"import [\w.]+ as (\w+)\s*", line)
                    if not name_of:
                        fail(n, f"import {m[1]} `as` one word, with nothing exposed: this script looks for the qualified names")
                        continue
                    for k, other in enumerate(lines):
                        for name in re.findall(rf"(?<![\w.]){name_of[1]}\.(\w+)", other):
                            narrow_used.add((module, m[1], name))
                            if name not in may:
                                fail(k, f"{m[1]}.{name}: NARROW_IMPORTS does not have this name for the module")
                    continue
                if m and m[1] in whole:
                    found.append((n, f"{m[1]} is a whole-program step"))
                if m and m[1] in helpers:
                    found.append((n, f"{m[1]} has the graph or a whole-program step in it, and is not in GRAPH_HELPERS"))
        if module.startswith(SCOPE):
            for name, text in types_of(code):
                if (module, name) in keyed and len(PLAIN.findall(text)) != KEYED_FIELDS.get((module, name), 0):
                    fail(0, f"{name} has {len(PLAIN.findall(text))} plain tables, and KEYED_FIELDS has another number")
            for name, a, b in declarations(lines):
                text = "\n".join(lines[a:b])
                at = [a + text[:m.start()].count("\n") for m in PLAIN.finditer(text)]
                for m in re.finditer(r"\b(\w+)\.([A-Z]\w*)", text):
                    if (imports(code).get(m[1]), m[2]) in plain and (imports(code).get(m[1]), m[2]) not in keyed:
                        at.append(a + text[:m.start()].count("\n"))
                if module in NARROW_IMPORTS and (module, name) in keyed and not re.match(r"type\b", lines[a]) and len(at) != KEYED_FIELDS.get((module, name), 0):
                    fail(a, f"{name} has {len(at)} plain tables, and KEYED_FIELDS has another number")
                for n in at:
                    if (module, name) in keyed:
                        keyed_used.add((module, name))
                    else:
                        found.append((n, f"{name}: a plain table that may be keyed by SpecId; use Reads.SpecTable or Reads.SpecSet"))
            # 5
            for m in TABLE.finditer(code):
                row = group(code, m.end()) if m[1] == "(" else m[1]
                n = code[:m.start()].count("\n")
                if re.search(r"\bMaybe\b", row):
                    if (module, re.sub(r"\s+", " ", row).strip(), "") not in ROW_MAYBES:
                        fail(n, f"the row `{row.strip()}` of a table has a Maybe, and ROW_MAYBES does not say what Nothing means")
                    else:
                        rows_used.add((module, re.sub(r"\s+", " ", row).strip(), ""))
                for name in re.findall(r"[\w.]*\b[A-Z]\w*", row):
                    home, _, short = name.rpartition(".")
                    of = imports(code).get(home) if home else exposed(code).get(short, module)
                    for other, text in types_of(codes.get(of, "")):
                        if other == short and not text.startswith("type alias"):
                            if (of, short) in ROW_CHOICES:
                                choices_used.add((of, short))
                            else:
                                fail(n, f"the row {of}.{short} of a table has constructors, and ROW_CHOICES does not have it")
                        if other == short:
                            for field in re.findall(r"(\w+)\s*:[^,}]*?\bMaybe\b", text) + ([""] if "Maybe" in text and not re.search(r"type alias[^=]*=\s*\{", text) else []):
                                if (of, short, field) in ROW_MAYBES:
                                    rows_used.add((of, short, field))
                                else:
                                    fail(n, f"the field {field} of the row {of}.{short} of a table is a Maybe, and ROW_MAYBES does not say what Nothing means")
        if found and module in open_:
            used.add(module)
        elif module not in whole:
            errors.extend(f"{module}:{n + 1}: {what}" for n, what in found)

        # 3
        if not imported:
            continue
        for n, line in enumerate(lines):
            if re.search(r"(==|/=)\s*\(?Reads\.|Reads\.(Known|Absent|NotLoaded)\b[^,()]*(==|/=)", line):
                fail(n, "an answer is compared; use a `case` with all three")
            if re.search(r"\bReads\.Absent\b(?!\s*->)", line) and module not in ANSWERING:
                fail(n, "only the modules in ANSWERING may say themselves that the program has no such thing")
        for n, branches in cases(lines):
            answers = [b for b in branches if re.search(r"\bReads\.(Known|Absent|NotLoaded)\b", b[1])]
            if not answers:
                continue
            for h, pattern, body in branches:
                if not re.match(r"Reads\.(Known|Absent|NotLoaded)\b", pattern):
                    fail(h, f"the branch `{pattern}` of a `case` on a Read hides which answers it takes")
                elif len(re.findall(r"\bReads\.", pattern)) > 1:
                    fail(h, "an answer inside another pattern")
                m = re.match(r"Reads\.NotLoaded\s+(\w+)$", pattern)
                if pattern.startswith("Reads.NotLoaded") and (not m or m[1].startswith("_") or not re.search(rf"\b{m[1]}\b", body)):
                    fail(h, "what is not loaded is not written down: name the Miss and note it, or return the NotLoaded")

        # 4
        decls = [(name, a, "\n".join(lines[a:b])) for name, a, b in declarations(lines)]
        states = {r"Reads\.Notes"} | {name for name, _, text in decls if text.startswith("type alias") and re.search(r"\bReads\.Notes\b", text)}
        states |= {
            rf"{alias}\.{name}" for alias, m in imports(code).items() for name, text in types_of(codes.get(m, ""))
            if m != READS and text.startswith("type alias") and re.search(r"\bReads\.Notes\b", text)
        }
        for name, a, text in decls:
            if (module, name) in asking and any(maybe_with(text, s) for s in states):
                fail(a, f"{name} asks other specializations and has a `Maybe ( .., state )`: on Nothing the notes are lost")
            for m in re.finditer(r"\(\s*Reads\.Noted\b", text):
                inside = re.sub(r"\([^()]*\)|\{[^{}]*\}", "", group(text, m.end()))
                if "," in inside and (module, name) not in NOTED_BESIDE:
                    fail(a, f"{name} has a state beside a Noted; put it inside, so that it goes with a result that is not used")
            if "Reads.noNotes" in text:
                if name in STARTING.get(module, ()):
                    started.add((module, name))
                else:
                    fail(a, f"{name} goes on without the notes so far; if it starts a walk, add it to STARTING")
            for m in re.finditer(r"\(", text):
                inside = group(text, m.end())
                if re.search(r",\s*Reads\.Notes\s*$", inside) and (module, name) not in PAIRS:
                    fail(a, f"{name} has a pair of a result and the notes; use a Reads.Noted")
            for m in re.finditer(r"\bReads\.andNotes\b", text):
                function = re.search(r"\(\s*\\\s*(?:\w+|\((?:[^()]|\([^()]*\))*\)|\{[^{}]*\})\s+(\w+)\s*->", text[m.end():])
                if function and not re.search(rf"\b{function[1]}\b", group(text, m.end() + function.end())):
                    fail(a, f"{name} drops the notes of a result")

    errors += [f"{m}: has nothing left that rule 1 or 2 forbids: take it off NOT_CONVERTED" for m in sorted(open_ - used)]
    errors += [f"{m}: no such module" for m in sorted((whole | BEHIND_SLICE | set(NARROW_IMPORTS)) - set(sources))]
    errors += [f"{m}: does not use {of}.{d}: take it off NARROW_IMPORTS"
               for m, rows in sorted(NARROW_IMPORTS.items()) for of, names in sorted(rows.items()) for d in sorted(names) if (m, of, d) not in narrow_used]
    errors += [f"{m} {d}: has no such table: take it off KEYED_OTHERWISE" for m, d in sorted(keyed - keyed_used)]
    errors += [f"{m} {d}: starts no walk: take it off STARTING" for m in sorted(STARTING) for d in sorted(STARTING[m]) if (m, d) not in started]
    errors += [f"{m}.{r} {f}: is no Maybe in a row: take it off ROW_MAYBES" for m, r, f in sorted(ROW_MAYBES - rows_used)]
    errors += [f"{m}.{r}: is no row with constructors: take it off ROW_CHOICES" for m, r in sorted(ROW_CHOICES - choices_used)]
    return errors


# (what it stands for, module, text in it, what takes its place, a part of the message)
FAULTS = [
    ("a type that is not filed taken for a specialization that does not exist", "Compiler.MonoOpt.ListCombinatorsRun", "(Registry.globals registry)", "(Array.map (Maybe.map Tuple.first) registry.reverseMapping)", "MAKES_REGISTRY"),
    ("the same in the facts", "Compiler.Facts.Load", "Registry.size g.registry", "Array.length g.registry.reverseMapping", "MAKES_REGISTRY"),
    ("a stored SpecId", "Compiler.Facts.Parts", "    { symbol : String\n", "    { symbol : Mono.SpecId\n", "only this build understands"),
    ("a stored closure number", "Compiler.Facts.Parts", "    , slice : String\n", "    , slice : Mono.LambdaId\n", "only this build understands"),
    ("a stored source position", "Compiler.Facts.Parts", "    , unit : String\n", "    , unit : A.Region\n", "only this build understands"),
    ("a stored function", "Compiler.Facts.Parts", "    , hoisted : Int\n", "    , hoisted : () -> Int\n", "only this build understands"),
    ("a stored SpecId in the form of the index", "Compiler.Facts.IndexFile", "    , members : List Int\n", "    , members : List Mono.SpecId\n", "only this build understands"),
    ("a stored source position in the form of a part's file", "Compiler.Facts.UnitFile", "    , slice : String\n", "    , slice : A.Region\n", "only this build understands"),
    ("a stored type in what a row is read as", "Compiler.Facts.Places", "    | Present Stored\n", "    | Present Mono.MonoType\n", "only this build understands"),
    ("the program of this build in the form of the index", "Compiler.Facts.IndexFile", "\nimport Dict exposing (Dict)\n", "\nimport Compiler.IR.Mono as Mono\nimport Dict exposing (Dict)\n", "imports the program of this build"),
    ("a position in a row", "Compiler.Facts.Rows", "    { split : Bool\n", "    { split : A.Region\n", "only this build understands"),
    ("a SpecId written as a number", "Compiler.Facts.Rows", "a |> specE call.callee |> int call.args", "a |> int call.callee |> int call.args", "a number of this build is written"),
    ("a member written as a number", "Compiler.Facts.Rows", "acc |> memberE ctx lambda.member |> bool", "acc |> int lambda.member |> bool", "a number of this build is written"),
    ("the graph", "Compiler.MonoOpt.InlineSimplify", "\nlambdaUid : Mono.LambdaId -> Int\n",
     "\npeek : Mono.MonoGraph -> Int\npeek _ =\n    0\n\n\nlambdaUid : Mono.LambdaId -> Int\n", "MonoGraph"),
    ("the constructor of the graph", "Compiler.MonoOpt.KnownCtorCase", "exposing (MonoExpr(..))", "exposing (MonoExpr(..), MonoGraph(..))", "MonoGraph"),
    ("a whole-program function", "Compiler.MonoOpt.KnownCtorCase", "Reads.noted Reads.noNotes ( node, stats )", "Reads.everythingLoaded ( node, stats )", "crashes on"),
    ("a table called whole by a pass", "Compiler.MonoOpt.Cse", "Reads.noted Reads.noNotes ( other, stats )",
     "Reads.noted (Reads.noNotes |> always Reads.fromAll |> always Reads.noNotes) ( other, stats )", "whole-program steps"),
    ("a whole-program module", "Compiler.MonoOpt.KnownCtorCase", "import Set\n", "import Set\nimport Compiler.MonoOpt.InlineRun as InlineRun\n", "whole-program step"),
    ("a plain table", "Compiler.MonoOpt.InlineSimplify", "    , notes : Reads.Notes\n", "    , notes : Reads.Notes\n    , extra : Array (Maybe Int)\n", "plain table"),
    ("a branch for the rest", "Compiler.MonoOpt.KnownCtorCase", "                Reads.Absent ->\n                    walkLet env knowns name bound body t st\n\n                Reads.NotLoaded miss ->\n                    walkLet env knowns name bound body t (noteMiss miss st)",
     "                _ ->\n                    walkLet env knowns name bound body t st", "hides which answers"),
    ("a miss without a name", "Compiler.MonoOpt.KnownCtorCase", "Reads.NotLoaded miss ->\n                    walkLet env knowns name bound body t (noteMiss miss st)",
     "Reads.NotLoaded _ ->\n                    walkLet env knowns name bound body t st", "not written down"),
    ("a miss that is not used", "Compiler.MonoOpt.InlineSimplify", "( Nothing, noteMiss miss ctx )", "( Nothing, ctx )", "not written down"),
    ("a comparison", "Compiler.MonoOpt.KnownCtorCase", "        value : Reads.Read Known\n        value =\n", "        absent =\n            knownOf env e == Reads.Absent\n\n        value : Reads.Read Known\n        value =\n", "compared"),
    ("notes that Nothing loses", "Compiler.MonoOpt.InlineSimplify", "-> ( Maybe MonoExpr, RewriteCtx )\ntryLoopify", "-> Maybe ( MonoExpr, RewriteCtx )\ntryLoopify", "notes are lost"),
    ("notes that a local function loses", "Compiler.MonoOpt.InlineSimplify", "            -> ( Maybe ( List ( Mono.MonoDef, Mono.MonoType ), MonoExpr ), RewriteCtx )\n",
     "            -> Maybe ( List ( Mono.MonoDef, Mono.MonoType ), MonoExpr, RewriteCtx )\n", "notes are lost"),
    ("a pass that says itself that all is loaded", "Compiler.MonoOpt.KnownCtorRun", "GivenRows.tableOf (Reads.loadedOf graph)", "GivenRows.tableOf (Reads.everything 7)", "ASSEMBLING"),
    ("a graph that a pass makes whole", "Compiler.MonoOpt.InlineRun", "        , loaded = loaded\n", "        , loaded = Loaded.everything\n", "ASSEMBLING"),
    ("a graph of which a pass says that its tables are whole", "Compiler.MonoOpt.InlineRun", "        , loaded = loaded\n", "        , loaded = Loaded.nodesOnly BitSet.empty\n", "ASSEMBLING"),
    ("a pass that says which rows of an earlier build were read", "Compiler.MonoOpt.KnownCtorRun", "GivenRows.tableOf (Reads.loadedOf graph)",
     "GivenRows.tableOf (always (Reads.loadedOf graph) (GivenRows.Beside mixed))", "ASSEMBLING"),
    ("a pass that looks at what a step before it missed", "Compiler.MonoOpt.KnownCtorCase", "\nrewriteNode :", "\npeek graph =\n    Reads.missedOf graph\n\n\nrewriteNode :", "SETTLES"),
    ("a crash in a module that is not listed for it", "Compiler.MonoOpt.MemberArityRun", "        MemberArity.arities\n    )\n",
     "        Reads.everythingLoaded (Reads.noted Reads.noNotes MemberArity.arities)\n    )\n", "CRASHING"),
    ("a plain table of members", "Compiler.MonoOpt.MemberArity", "    { closures : Reads.MemberTable ParamCounts\n", "    { closures : Dict Int ParamCounts\n", "plain table"),
    ("a callee that is not loaded taken for one with no node", "Compiler.MonoOpt.CallStaging",
     "                Reads.Absent ->\n                    Reads.Known Mono.StageCurried\n\n                Reads.NotLoaded miss ->\n                    Reads.NotLoaded miss",
     "                _ ->\n                    Reads.Known Mono.StageCurried", "hides which answers"),
    ("a global that is not loaded taken for noSpec", "Compiler.MonoOpt.MemberArity",
     "                Reads.Absent ->\n                    Reads.Known (Unknown \"noSpec\")\n\n                Reads.NotLoaded miss ->\n                    Reads.NotLoaded miss",
     "                Reads.Absent ->\n                    Reads.Known (Unknown \"noSpec\")\n\n                Reads.NotLoaded _ ->\n                    Reads.Known (Unknown \"noSpec\")", "not written down"),
    ("a split define that is not loaded", "Compiler.MonoOpt.WrapCallables", "( Nothing, Reads.note miss notes )", "( Nothing, notes )", "not written down"),
    ("an erased constructor that is not loaded", "Compiler.MonoOpt.EraseWrappers", "{ cnt | notes = Reads.note miss cnt.notes }", "cnt", "not written down"),
    ("an equal call that is not loaded", "Compiler.MonoOpt.Cse", "{ acc | notes = Reads.note miss acc.notes }", "acc", "not written down"),
    ("a call that may be one of elm/bytes", "Compiler.MonoOpt.CafHoist", "{ ctx1 | notes = Reads.note miss ctx1.notes }", "ctx1", "not written down"),
    ("a merged constant that is not loaded", "Compiler.MonoOpt.CafDedupe", "( Reads.note miss notes, count )", "( notes, count )", "not written down"),
    ("a plain table of lambda keys", "Compiler.MonoOpt.LambdaHome", "    , complete : Reads.MemberTable ()\n", "    , complete : Set Int\n", "plain table"),
    ("a member that is not loaded taken for one without closures", "Compiler.MonoOpt.AbiCloning",
     "        Reads.NotLoaded miss ->\n            ( Mono.MonoCall region func args resultType callInfo, noteMiss miss ctx )",
     "        Reads.NotLoaded _ ->\n            ( Mono.MonoCall region func args resultType callInfo, ctx )", "not written down"),
    ("the specializations of a global that are not loaded taken for none", "Compiler.MonoOpt.AbiCloning",
     "                            Reads.Absent ->\n                                no \"papNoSpec\"\n\n                            Reads.NotLoaded miss ->\n                                PsNotLoaded miss",
     "                            _ ->\n                                no \"papNoSpec\"", "hides which answers"),
    ("a plain table of members for the stamps", "Compiler.MonoOpt.AbiCloning", "    { members : Reads.MemberTable Instances.MemberInfo\n",
     "    { members : Dict Int Instances.MemberInfo\n", "plain table"),
    ("a home that is not loaded", "Compiler.MonoOpt.Instances", "{ acc | notes = Reads.note miss acc.notes }", "acc", "not written down"),
    ("an entry of a table that is not loaded, in a unit key", "Compiler.GenerateMlir.Slices",
     "            maybeE f Nothing acc\n\n        Reads.NotLoaded miss ->\n            noteMiss miss acc",
     "            maybeE f Nothing acc\n\n        Reads.NotLoaded _ ->\n            maybeE f Nothing acc", "not written down"),
    ("a body that is not loaded taken for one that is not copied", "Compiler.GenerateMlir.Slices", "Reads.withMiss miss (Reads.known ( Nothing, memo ))", "Reads.known ( Nothing, memo )",
     "not written down"),
    ("a constant that is not loaded taken for none", "Compiler.GenerateMlir.Slices", "Reads.withMiss miss (Reads.known False)", "Reads.known False", "not written down"),
    ("the names of closures as a plain table", "Compiler.GenerateMlir.Slices", "    , notes : Reads.Notes\n    , memo : Memo\n    }\n\n\n{-| Returns the slice",
     "    , notes : Reads.Notes\n    , memo : Memo\n    , names : Dict Int String\n    }\n\n\n{-| Returns the slice", "plain table"),
    ("a function that a callback is passed to, not loaded", "Compiler.MonoOpt.ListTemplate",
     "                            Reads.NotLoaded miss ->\n                                Reads.NotLoaded miss\n    in\n    firstKnown", "                            Reads.NotLoaded _ ->\n                                Reads.Absent\n    in\n    firstKnown", "not written down"),
    ("a row that needs the decision", "Compiler.GenerateMlir.StructReturn", "import Hash\n", "import Hash\nimport Compiler.GenerateMlir.StructReturnRun as StructReturnRun\n", "whole-program step"),
    ("a row with a table of the others", "Compiler.GenerateMlir.ParamSplit", "    , needs : Expr.SplitNeeds\n", "    , needs : Dict Int (List Int)\n", "plain table"),
    ("the facts of a node made from the graph", "Compiler.GenerateMlir.SpecFacts", "\nshapeOf : { a | constructor : Maybe Constructor } -> Maybe Mono.CtorShape\n",
     "\npeek : Mono.MonoGraph -> Int\npeek _ =\n    0\n\n\nshapeOf : { a | constructor : Maybe Constructor } -> Maybe Mono.CtorShape\n", "MonoGraph"),
    ("a decision that takes a row for granted", "Compiler.GenerateMlir.ParamSplitRun", "import System.Crash exposing (crash)\n",
     "import System.Crash exposing (crash)\n\n\npeek rows =\n    Reads.wholeAnswer (Reads.ofSpec 0 rows)\n", "CRASHING"),
    ("what to load, dropped", "Compiler.MonoOpt.KnownCtorCase", "\nrewriteNode :", "\npeek noted =\n    Reads.toLoad noted\n\n\nrewriteNode :", "SETTLES"),
    ("a result taken out", "Compiler.MonoOpt.Instances", "\nsiteFingerprint :",
     "\npeek noted =\n    case Reads.outcome noted of\n        Reads.Whole a ->\n            a\n\n        Reads.ToLoad _ ->\n            0\n\n\nsiteFingerprint :", "SETTLES"),
    ("a pair that a pattern can take apart", "Compiler.MonoOpt.Instances", "\nsiteFingerprint :",
     "\npeek : Reads.Notes -> ( Int, Reads.Notes )\npeek notes =\n    ( 0, notes )\n\n\nsiteFingerprint :", "a pair of"),
    ("a maker that says itself what is loaded", "Compiler.MonoOpt.KnownCtorCase", "\nrewriteNode :", "\npeek =\n    Reads.everything 0\n\n\nrewriteNode :", "whole-program steps"),
    ("notes, dropped", "Compiler.MonoOpt.Instances", "(\\repPrint notes ->", "(\\repPrint _ ->", "drops the notes"),
    ("notes, named and dropped", "Compiler.MonoOpt.Instances", "|> Reads.andNotes notes\n                                        (\\print after -> Reads.noted after", "|> Reads.andNotes notes\n                                        (\\print after -> Reads.known", "drops the notes"),
    ("a state beside a Noted", "Compiler.MonoOpt.KnownCtorCase", "Stats -> Reads.Noted ( Mono.MonoNode, Stats )\nrewriteNode", "Stats -> ( Reads.Noted Mono.MonoNode, Stats )\nrewriteNode", "beside a Noted"),
    ("a walk that starts again", "Compiler.MonoOpt.KnownCtorCase", "{ st | notes = Reads.note miss st.notes }", "{ st | notes = Reads.note miss Reads.noNotes }", "without the notes so far"),
    ("Absent from a module that only reads", "Compiler.MonoOpt.CafDedupe", "\nredirect :", "\npeek row =\n    Maybe.withDefault Reads.Absent (Maybe.map Reads.Known row)\n\n\nredirect :", "ANSWERING"),
    ("a Maybe in a row", "Compiler.MonoOpt.AbiCloning", "    , tipe : Mono.MonoType\n    }\n\n\n{-| What is counted", "    , tipe : Mono.MonoType\n    , signature : Maybe Signature\n    }\n\n\n{-| What is counted", "ROW_MAYBES"),
    ("a Maybe in a row that is no record", "Compiler.MonoOpt.WrapCallables", "redirect : Reads.SpecTable Mono.SpecId", "redirect : Reads.SpecTable (Maybe Mono.SpecId)", "ROW_MAYBES"),
    ("a lookup function", "Compiler.MonoOpt.WrapCallables", "redirect : Reads.SpecTable Mono.SpecId", "redirect : (Mono.SpecId -> Maybe Mono.SpecId)", "plain table"),
    ("a list of specializations to look in", "Compiler.MonoOpt.WrapCallables", "redirect : Reads.SpecTable Mono.SpecId", "redirect : List Mono.SpecId", "plain table"),
    ("a lookup function with a default", "Compiler.MonoOpt.WrapCallables", "redirect : Reads.SpecTable Mono.SpecId", "redirect : (Mono.SpecId -> Int)", "plain table"),
    ("a lookup function by symbol", "Compiler.MonoOpt.WrapCallables", "redirect : Reads.SpecTable Mono.SpecId", "redirect : (String -> Maybe Int)", "plain table"),
    ("one more table in an excepted type", "Compiler.GenerateMlir.Slices", "    , inline : Dict Int Shallow\n", "    , inline : Dict Int Shallow\n    , workers : Dict Int Bool\n", "KEYED_FIELDS"),
    ("a row that says no with a constructor", "Compiler.GenerateMlir.StructReturn", "import Hash\n",
     "import Hash\n\n\ntype Peek\n    = Yes\n    | No\n\n\npeek : Reads.SpecTable Peek -> Int\npeek _ =\n    0\n", "ROW_CHOICES"),
    ("a list by specialization", "Compiler.MonoOpt.WrapCallables", "redirect : Reads.SpecTable Mono.SpecId", "redirect : List ( Mono.SpecId, Mono.SpecId )", "plain table"),
    ("a plain table over two lines", "Compiler.MonoOpt.WrapCallables", "redirect : Reads.SpecTable Mono.SpecId", "redirect :\n    Dict\n        Int\n        Int\n   ", "plain table"),
    ("another module's name for a plain table", "Compiler.MonoOpt.AbiCloning", "    , texts : Reads.MemberTable String\n", "    , texts : Mono.LambdaFacts\n", "plain table"),
    ("a module elsewhere that has the graph", "Compiler.MonoOpt.KnownCtorCase", "import Set\n", "import Set\nimport Compiler.Monomorphize.Prune as Prune\n", "GRAPH_HELPERS"),
    ("notes that Nothing loses, by themselves", "Compiler.MonoOpt.WrapCallables", "\nredirect :", "\npeek : Reads.SpecTable Int -> Maybe ( Int, Reads.Notes )\npeek t =\n    always Nothing (Reads.ofSpec 0 t)\n\n\nredirect :", "notes are lost"),
    ("code generation that takes the table for whole", "Compiler.GenerateMlir.Expr", "(\\specId -> Reads.inSlice specId workers)",
     "(\\specId -> Reads.wholeAnswer (Reads.ofSpec specId workers))", "CRASHING"),
    ("code generation that answers a miss itself", "Compiler.GenerateMlir.TailRec", "Reads.inSlice specId ctx.tables.constructors of",
     "(if Reads.has specId ctx.tables.constructors then Nothing else Nothing) of", "behind the slice guarantee"),
    ("a pass that reads as code generation does", "Compiler.GenerateMlir.Slices", "\nemptyMemo : Memo\n",
     "\npeek ctx =\n    Reads.inSlice 0 ctx.tables.symbols\n\n\nemptyMemo : Memo\n", "behind the slice guarantee"),
    ("a restriction made elsewhere", "Compiler.GenerateMlir.StructReturn", "import Hash\n",
     "import Hash\n\n\npeek t =\n    Reads.onlyAsked \"\" t\n", "GUARD_ONLY"),
    ("a plain table in code generation", "Compiler.GenerateMlir.Expr", "\nlambdaSymbolOf : Ctx.Context",
     "\npeek : Dict.Dict Mono.SpecId Int -> Int\npeek _ =\n    0\n\n\nlambdaSymbolOf : Ctx.Context", "plain table"),
    ("the graph in the module that decodes bodies", "Compiler.Pipeline.Bodies", "\nafterIn : After ->", "\npeek : Mono.MonoGraph -> Int\npeek _ =\n    0\n\n\nafterIn : After ->", "MonoGraph"),
    ("the registry there", "Compiler.Pipeline.Bodies", "\nafterIn : After ->", "\npeek : Mono.SpecializationRegistry -> Int\npeek _ =\n    0\n\n\nafterIn : After ->", "SpecializationRegistry"),
    ("another name of Steps there", "Compiler.Pipeline.Bodies", "\nafterIn : After ->", "\npeek =\n    Steps.monomorphize\n\n\nafterIn : After ->", "NARROW_IMPORTS"),
    ("another name of the solver's engine there", "Compiler.Pipeline.Bodies", "\nafterIn : After ->", "\npeek =\n    Engine.slotOf\n\n\nafterIn : After ->", "NARROW_IMPORTS"),
    ("a name of Steps without its module there", "Compiler.Pipeline.Bodies", "import Compiler.Pipeline.Steps as Steps\n", "import Compiler.Pipeline.Steps as Steps exposing (PreMono)\n", "nothing exposed"),
    ("a whole-program function there", "Compiler.Pipeline.Bodies", "\nafterIn : After ->", "\npeek =\n    Reads.everything 0\n\n\nafterIn : After ->", "whole-program steps"),
    ("another whole-program module there", "Compiler.Pipeline.Bodies", "import Dict exposing (Dict)\n", "import Dict exposing (Dict)\nimport Compiler.MonoOpt.InlineRun as InlineRun\n", "whole-program step"),
    ("one more table in what the solver gets there", "Compiler.Pipeline.Bodies", "        keys : Dict String String\n", "        more : Dict Int Int\n        more =\n            Dict.empty\n\n        keys : Dict String String\n", "KEYED_FIELDS"),
    ("one more table in the program there", "Compiler.Pipeline.Bodies", "    , whole : TOpt.GlobalGraph SharedType.Var\n    , outside : AssignMVarIds.Outside SharedType.Var\n    , bodies :", "    , whole : TOpt.GlobalGraph SharedType.Var\n    , known : Dict Int Int\n    , outside : AssignMVarIds.Outside SharedType.Var\n    , bodies :", "KEYED_FIELDS"),
    ("a plain table elsewhere there", "Compiler.Pipeline.Bodies", "\nafterIn : After ->", "\npeek : Dict Int Int\npeek =\n    Dict.empty\n\n\nafterIn : After ->", "plain table"),
    ("an open table type", READS, "\n    , SpecTable, ofSpec", "\n    , SpecTable(..), ofSpec", "exposed"),
]


def self_test(sources):
    missed = 0
    for what, module, old, new, message in FAULTS:
        if sources[module].count(old) < 1:
            result = "NOT PLANTED (the text is gone from the source; adapt FAULTS)"
        else:
            errors = check({**sources, module: sources[module].replace(old, new)})
            result = "found" if any(e.startswith(module + ":") and message in e for e in errors) else "MISSED"
        missed += result != "found"
        print(f"{result}: {what} ({module})")
    return missed


args = [a for a in sys.argv[1:] if a != "--self-test"]
if len(args) != 1:
    sys.exit(__doc__)
SRC = os.path.join(args[0], "compiler", "src")
sources = {
    os.path.relpath(p, SRC)[:-4].replace(os.sep, "."): open(p, encoding="utf-8").read()
    for p in glob.glob(f"{SRC}/**/*.elm", recursive=True)
}
errors = check(sources)
for e in errors:
    print(e)
print(f"check-whole-program-reads: {len(sources)} modules, {len(errors)} errors, {len(BEHIND_SLICE)} modules behind the slice guarantee, {len(NOT_CONVERTED)} not converted yet")
if "--self-test" in sys.argv and not errors:
    missed = self_test(sources)
    print(f"self-test: {len(FAULTS) - missed} of {len(FAULTS)} planted faults found")
    sys.exit(1 if missed else 0)
sys.exit(1 if errors else 0)
