# The stored facts

After a build, the setting `names.facts` leaves files that say what the build found out about each specialization. They are for a
later build that leaves out the parts of the program that did not change (plans/per-module-work-skipping.md, stages 5 and 6). With the value `skip`
a build does that ("The build that leaves work out" below): it runs the passes after the monomorphizer on the parts that an edit
concerns, takes the output of the others from the fragment cache, and writes the facts of the parts that it made. The other values but `on` are for tests. With
them the files are written, read back by the checks, and used to predict which parts an edit changes ("The prediction" below). The prediction runs
beside a full build and is checked against it. The value `partial` runs what `skip` runs before the full build, and compares everything that it made
with the full build ("The partial run" below): it is the proof of `skip`.

The default is `off`. `skip` is built and tested, and every test of it sets the value itself, but it is not the default yet: after most edits of a large
program a build with it still takes longer than one that keeps no facts, and its first clean build takes longer too, because it writes the facts. The plan
(plans/per-module-work-skipping.md, stage 6) turns it on when a build after a small edit is faster with it. The default is one word in
`Compiler.Config.default`.

`names.facts` has these values:

| Value | What the build does |
|---|---|
| `off` | nothing. The default |
| `skip` | makes only the parts that the edit concerns, and writes their facts; makes everything and writes all facts when it cannot ("The build that leaves work out") |
| `on` | makes everything and writes the facts |
| `predict` | also predicts what changed since the last build, and fails when a part changed that was not predicted |
| `verify` | also reads the facts back and makes the output a second time from them ("Checks") |
| `partial` | what `predict` does, and before the full build it makes the predicted parts on their own from the facts of the last build, and fails when they are not those of the full build ("The partial run") |

`names.factsMost` is how much of the program, in percent, a prediction or a partial run may look at before it gives up (`too-many`); the default is 50, and 0
takes the limit away. It changes nothing that is stored, so the key of the stored facts does not cover it, and it does not switch the facts off as the
settings under `test` do.

A *part* is an output unit of the fragment cache with the specializations in it (`UnitsRun.partOf`), also those that were dropped after they
had been inlined everywhere. The setting needs `incremental`: with it off nothing of this page happens, and the output is that of a compiler
without it, byte for byte. `Compiler.Facts.Mode.refusal` says in which builds no facts are kept, and why; the reason is on the `FACTS` line of
`--stats` (`written=0 reason=`). Such a build makes everything. So does one with the value `skip` that keeps no output for the next build (text
output, `endEarly` off, no store): it could not leave work out and its facts would serve nobody, so it writes none (`reason=output-not-kept`,
`Generate.writeProgram`).

## Code

| Module (`Compiler/Facts/`) | What it does |
|---|---|
| `Mode` | says when facts are kept |
| `Gather` | takes the rows from the steps while they run. Nothing is computed twice and no slice is made twice |
| `Rows` | the row types, and how each is written and read |
| `Hashes` | the hashes of rows and of what a part asks for |
| `Assemble` | puts the rows into parts and the index, with stable names |
| `Parts` | what a part and the index hold |
| `UnitFile` | the format of the file of a part, and its readers by position |
| `IndexFile` | the format of the index, and its readers by position |
| `Places` | numbers, names and texts read at a position of some bytes: what the readers of the index are made from |
| `Files` | writes and reads them in the store (`Compiler/GenerateMlir/Store.elm`) |
| `Load`, `GivenRows` | rows with the numbers of this build, from which the steps make their tables |
| `Sound` | checks that the files agree with each other |
| `PartialRun` | runs the passes and code generation on the parts that join, makes the whole output and the facts from them, and for `partial` compares all of it with the full build |
| `Types` | what was chosen for each custom type, before and after erasure |
| `Decisions` | what code generation decides for a function with the help of others, from rows alone |
| `Program` | the program as the index describes it, with some parts replaced, and what depends on all of it |
| `Predict` | the parts that an edit changes, in rounds |
| `PredictRun` | runs the prediction in a build that makes everything, and compares |

`Compiler/Monomorphize/Solver/StateChanges.elm` compares two state files. It digests nothing: a section of the state file has a digest of 16 bytes for
each of its specializations, and the file has for each section a hash of its records and a hash of its names (state file format 9,
`SpecState.FileSection`). Two sections with the same two hashes are the same and are not read, and in the others two specializations are compared by
key, digest and the hash of the name. Whoever writes a section writes the digests of its records and names, so a file never brings the digests of other
bytes (MONO_064).

The state file and the definitions file of the monomorphizer are read in the direct style of the module `Fast`: a decoder is a plain function from the
bytes and an offset to the next offset and a value (`Compiler/Monomorphize/Solver/SpecDecode.elm`, `Utils/Bytes/Direct.elm`). The modules of the table
above read their files with the decoders of the same names in `SpecCodec`, in the style of `Bytes.Decode`. The two read the same bytes to the same
values (MONO_062), and the bytes that the encoders write do not depend on how an encoder is built (MONO_063).

In a build with `names.facts` at `partial` or `skip` the node of a specialization that is taken from the state file stays there as bytes until a step
asks for it (`SpecState.Left`, MONO_065). The graph that the monomorphizer returns then has a part of the nodes and says so, and the partial run reads
the nodes of the parts that it loads. A record whose node the checks of every build could report or change has a flag and is read at once (state file
format 10, `Compiler/Monomorphize/NodeChecks.elm`, MONO_066), and so is a record with writes or with a type variable in one of its types.

A section of the state file also says what its rows would tell: how wide its strings and rows are in bytes, how many of the rows are lambda-set
members, which globals they name, and for each record whether one of its rows has a type variable (format 11, `SpecState.RowFacts`, MONO_067). So a
build can decide what it needs of a section before it reads a row. What a section says is compared with its rows whenever these are read. The head of
the file has the limit on the size of a type (`mono.limits.specTypeNodes`) under which it was written: a build with a lower limit measures every type.

In a build that may leave nodes in the file, a specialization of the file is put into the registry when something asks for it: a rule at the load (the
roots, and what must be read at once), or a demand, which finds it by its filing key (`SpecState.load`, `Engine.Indexed`, MONO_068). The type of every such hit
is compared with that of the demand (MONO_069). The `STATE` line counts what was filed by which rule. The rest of the file is read before the graph leaves
the monomorphizer, so only a build with `names.facts` at `skip` can gain from it, once the steps after the monomorphizer ask in the same way.

The rest is read after the merge of equal specializations (`SpecState.complete`). The steps before it, which decide the sections to make, settle the lambda sets
and merge, file what they look at (MONO_070).

A node that was left in the file and cannot be read when it is asked for is no crash: the monomorphizer starts again without the file, a run on parts gives up with
the reason `damaged-state-file`, and a build that makes everything monomorphizes again (MONO_071). The file was checked against its hash before, so only a
compiler that wrote it wrongly can be the cause.

Such a build gives the right output, so nothing but its log shows that something was wrong. Under `--stats` it prints `FELL-BACK from=STEP reason=TEXT`. The step is
`read` (the state file is refused as a whole), `definitions` (the definitions file cannot be read), `loop` (the work loop or a step after it found an error in the
file), `run` (the monomorphizer failed with the files and not without them) or `nodes` (a node that was left cannot be read for the full build). The run on parts says
`damaged-state-file` instead. Every test fails on the line or on that word, except those that damage the files (`fell_back` in
`test/scripts/small_edits_common.py`).

## Files

- One file for each part, named by the hash of its content. After an edit only parts with other content are written.
  A part whose file is there already is not written, but the file is read and its hash compared: it can be one that no index has named for some builds.
  The file is laid out so that a build reads of it only the functions that it asks for ("The file of a part", below).
- One index, under the key of the entry point. It names each part file, the state file and the definitions file by hash. It is written last, by one
  rename, so what it names is there. A build that fails writes none of them.
  It has two things (`IndexFile`, format 10; the comment at the top of the module has every section). First a head: what the build knows of the
  whole program, as columns of numbers of one width each: for each part its label, the hash of its file, the key of its unit, how many
  specializations it has and where its segment ends; the custom types before the representations were chosen and after that, each by the hash of
  its layout key (`Types.keysOf`) with a hash of what was chosen for it; the members of lambda sets that a part asks for, each with what it stands
  for; the types that are another one once wrappers are erased; and, as lists of compact bytes, the roots, the units of each module, the blocked
  members, the open declared types and the types with another form (`Parts.Index`). Then, for each part in the order of the units, a _segment_:
  bytes that stand alone and say nothing of another part but names of specializations. So the segment of a part is the same bytes in every index
  of a program in which the part is the same, and a build that does not make the part again copies it.
  A segment has a _graph part_ and a _rows part_. The graph part has columns: the names (its own specializations first, then the others that it
  names, each list sorted), for each specialization its flags, arity, what it shows, its global, and its lists (refs, needs, edges, holds, calls,
  the names of its chain), what the part reads of the state file and of other parts, and what it _asks of the rest of the program_: for each other
  specialization whether it is asked for before the end of inlining (`early`) or after it (`late`), and the types, layouts, members and fits that
  the part asks for. The head has a hash of the graph part of each segment. The rows part has the three rows `adds`, `graph` and `chain` of each
  specialization with tables of strings and type rows of its own; the file of the part has these rows too, and the rows part leaves the index when
  the last of its readers asks by function.
  What a part asks for was a file of its own before (the readers). It has nothing that the parts do not have, but there are hundreds of parts, and
  reading them all takes too long. A type is named by the hash of its layout key, since the tables of the build have one entry for each key and a
  part can have the type in another form: with a type variable, or with other lambda sets in a function inside it. The tables of the head have every
  custom type of the build and no other, so a type that a part asks for and that no table has is one whose key the table lacks; a build in which a
  table gets it sees a change (`Predict.startWith` compares the tables by key, and a key on one side only counts as changed). An ask that has no
  place in a list is counted for its part (`lost`), and a part with any joins in every build (`no-place`). The line `FACTS written=1` has both
  counts (`asksWithoutPlace`, `asksOfNoTable`).
  A build opens every segment once at its start (`IndexFile.open`). That checks the directory, the counts, the widths, and every number of the
  columns: that it names a function, a name or a text that is there, that the names are in their order, and that the flags of a function say which of
  its rows there are. No row is read then. `Predict` and `Program` afterwards ask for what they need of one function by its position in its segment
  (`IndexFile.refsAt`, `rowAt` and the others). `Load.beside` still reads the three rows of every function, since the tables of a round are made from them; one that cannot
  be read ends that with `damaged-index`. A row that cannot be read is `Unreadable` to whoever asks, which is never the same as a function without the row (the flags say which
  it is): it counts as a change, or as nothing said where something said would let a part keep its facts. `IndexFile.decodeSegment` reads a segment whole, for the
  checks (`verify`, `partial`), the lists of a new segment and the tests; the readers give what it gives (`IndexFileTest`).

The index names the state file and the definitions file that it goes with, by their hashes, and it is of use only to a build that reads just these. A build that
ends at check 2 writes new files for the same program, so it gives the index their hashes (`Files.renamed`). It does so only for an index that names the files that this
build has read. If it names others, a build in between has left no facts (the setting was off, or a file could not be written), and the index is that of an older program.
It is removed then. `check-facts-files.py`, `older`, has these cases.
- All are in the manifest of the store, so a sweep keeps them.
- The store key and the header of each file cover the compiler and the settings. `IndexFile.format` is the version of the format of the index,
  and `UnitFile.format` that of the file of a part. Both change with the layout of a row.
- A file that is missing, short, damaged or of another format gives "no facts" with a reason. The reader never crashes.
- A build whose check fails ("wrongly called unchanged", or a difference between the partial run and the build) has written its facts before the check. It then
  puts an empty file in place of the index (`Files.spoil`), so that the same build again has no facts to predict from, makes everything, and says
  `predicted=0`. Without that the second build would find nothing changed and be green.

### The file of a part

`UnitFile` has the format (9) and the only readers. The comment at the top of the module has every field with its position. In short:

| Piece | What it has |
|---|---|
| head, 52 bytes | the format, how many functions, names, strings and type rows there are, the number of hoisted constants, which string is the label, the key of the unit, and where the tail starts |
| names | 13 bytes each: the part's own functions first, in their order, then every other function that the file names |
| directory | 112 bytes for each function: its symbol, its four offers, the hash of its slice, the places of its eight rows (source, inline, optimize, closures, emit, adds, graph, chain; 0 for a row that it does not have), and the place of its area |
| two position tables | where each string and each type row starts, and where the last one ends |
| strings, type rows | the strings that rows and the tail name, then the label, then the symbol of each function; a type row names only rows before it |
| areas | one for each function: six lists of names (inlined, copies, called, before, final, stamped), then its rows |
| tail | what the part asks of other parts, and its lists of types, layouts and members |

A _position_ of a function is its place in the directory, and the index has it: the rows of a part in the index are in the order of the file
(`Load.Listed`). The three rows `adds`, `graph` and `chain` are in the file and in the index, with the same content (`Sound` compares them).

**One hash.** A file of a part is found under the hash of its bytes. The store hashes the bytes of such an entry
once when it reads it, compares that with the hash in the header and with the name (`Store.readNamed`), and removes an entry where they differ.
What the readers below see has the right hash, so they deal with bytes that are whole and are still not what `UnitFile.encode` writes: a file
that another version of the compiler left under the same stamp, or one that was changed and given a new hash.

**Opened, or read whole.** `UnitFile.open` reads the head and nothing else. It checks the format, that every table lies inside the bytes and
before the tail, that the pieces follow each other without a gap (the first string where the tables end, the first type row where the strings
end, the first area where the type rows end), and that the strings are those of the rows, the label and one symbol for each function. After it,
no count of the head is larger than a quarter of the width of the file, so a count is never believed that the bytes cannot hold. The readers by
position (`nameAt`, `functionAt`, `rowAt`, `stringAt`, `typeRowAt`, `tailOf`) each check what they read against the tables: a string and a type row
lie where the table says and in its order, a number is written in as few bytes as it needs, the lists of a function end where its first row starts,
and a row ends where the next one starts or where the area ends. `rowAt` has three answers: the function has no such row, the row, or bytes that
cannot be read. The third never stands for the first: a row that cannot be read makes its part join (`unreadable`), or the build make everything.
`UnitFile.decode` reads the whole file with all of these checks, and takes exactly the bytes that `encode` writes for some part, but that it does
not look whether a string is UTF-8.

A build opens the file of each part that it needs rows of (`Files.openParts`): the hash, and `open`. It then reads the functions that it asks
for, by their positions in the index, after it has found the name of each at that position in the file (`PartialRun.positionsIn`; another name
there is `wrong-part`, and so is a file whose label is not that of the index). `Load.addSpecsBeside` reads the lists and five rows of each such
function, and of the strings and type rows only those that these rows name. A file is read whole only where all of it is used: for a part that
has joined, whose old content the round starts from (`PartialRun.reading`, kept in `Start.whole`; a file that opens and cannot be read whole is
`damaged-part`), by `verify` (`Files.readParts`), and where a part is written. So the cost of a file to a build is one hash over its bytes and
then what the build reads, not the size of the part.

`UnitFileTest` has the smallest file byte by byte, random and hand-made parts written and read back both ways, every word of the head and every
byte of some files changed, and files cut short: the readers end, and what `decode` takes is what `encode` writes. `check-facts-files.py`,
`damage, sealed`, changes counts and positions in the files of a store, gives each file its new hash and the index its new name, and builds.
`facts_files.py` reads the format a second time, with every check of `decode`, for the scripts that compare facts.

Facts hold no number of the build that wrote them: no SpecId, lambda id, number of a member or of a type variable, and no source position.
They do not hold which two type variables are the same one either. A type variable that is left after the solver is fixed by nothing. One that stands for any
value is a boxed value, and whether two such variables in one row are one variable depends on how the build came by its records: a build that reads
two records from the state file gives each its own variables, and a build that makes them shares one. So every such variable is written as the one
variable that stands for them all (`SpecCodec.varRow`, `TypeIds.boxedMVarId`), as in the name of a specialization (`Mono.specKeyType`) and in the types
of a unit (`UnitRecord`). Without that the row of code generation of a parser function differed between a clean and a warm build of the same source
(corpus case `free-variable-number`). A variable of numbers keeps its number in the row, counted by first occurrence.
So a step must not decide by such a number either, nor by which boxed variables are the same. A type that is read from a row has other type variables than the same type in a node, and
`Mono.eqLayout`, by which a call is matched with the closures that it can reach, takes two boxed variables for the same whatever their ids.

This is sound because the question at each of these places is whether code made for one type can be given a value of the other, and a boxed
variable is a boxed value whatever its number. A variable never fits a known type, and all types of one value have the same layout
(MONO_029), so a call whose type has a variable reaches a function whose type has one there too. More can fit than when numbers
counted, so no place may take the first thing that fits:

| Place | What is compared | When more than one fits |
|---|---|---|
| `Instances.joinGroup` | signatures and captures of the closures of one member | they share a group, which a call may use only if their captures and their code are the same |
| `Instances.checkCopy` | a copy of a closure and the groups in its home | cannot be: groups have different signatures. A copy that differs from its group closes the group to calls |
| `AbiCloning.resolveInGroups`, `stagedScan`, `flattenedScan` | the whole signature | cannot be, for the same reason |
| `AbiCloning.papScan` | the parameters after those already given | the call gets none (`papAmbiguous`) |
| `AbiCloning.matchSpec` | the types of a global's specializations | the one with the call's lambda sets (`Mono.eqKeySpec`), else none |
| `AbiCloning.papResolve` | the same, for a partial application | none |
| `Borrow.LssFacts.matchGlobal` | the same, for a borrow signature | none |
| `Translate.refineAccessType` | a type without variables | does not come up |

Two specializations of one global cannot differ in the numbers alone, because the registry's key ignores them. No place needs to know that two
variables are the same variable. `Compiler/MonoOpt/OpenTypesTest.elm` has a case for each of the matches.
Specializations are named by a 104-bit hash of their symbol, members of lambda sets by their 52-bit hash, closures by their symbol. Two
specializations with one name mean that no facts are written (`reason=names-clash`).

## What is stored

| Row | Where | From | For |
|---|---|---|---|
| source | part | `RepresentationChoice.Facts`, home types | the choice of representations |
| adds | index | the same, only where it can say something: a constructor, a meet of two types, a use at another type | the check that no value has two forms, over the whole program. The choice itself looks only at the constructors in the state file |
| inline | part | summary (body, cost, arity, loop), known constructor | the inliner and what follows it |
| graph | index | lambdas with their verdict, calls | homes of lambdas, call cycles |
| optimize | part | stage split, signature, arity, how it is called | global optimization |
| closures | part | layout groups, copies, adopted members, arities, `List` stamp | members of lambda sets |
| emit | part | signature, constructor, bodies to copy | code generation of others |
| chain | index | `$sret`, `$psplit`, constant thunk, `$hashed`, list template | decisions that follow calls (rule 1) |
| offers | part | one hash for each of source, inline, optimize, emit | to see whether a reader must be made again |
| asks | part | for each other part, the names read there and one hash of their offers | the same |
| types | part | `erasures`, `tested`, `layouts` | asks of rule 2 |
| members | part | all members in these types, with their origin | asks of rule 4 |
| references | part | as monomorphized, once inlined, final, copied bodies, and those kept in the program after the inliner through the lambdas that a specialization calls (`called`, from `AbiCloning.calledHomes`) | liveness and users (rule 5). `inlined` with `called` are the call edges that code generation has when it decides which bodies bytes fusion may copy |
| references | index | final | users of each specialization |
| needs | index | specializations that only a stamp of a call names, such as a wrapper of a kernel function | liveness. Without them such a wrapper looks unused |
| live, loops, arity, decided | index | the end of the build | what the last build found for each specialization by looking at the whole program, to compare with what is found now. `decided` is a hash |
| shows | index | what a specialization shows global optimization of its arity | which globals have other arities now (D4) |
| fits, erased | index | types of the local variables and own parameters that stand for one member, with the position of the member; the wrappers that are erased, by what is left of each | which parts have a value that a new or changed specialization fits (D7, D8) |
| homeTypes | index | one hash for each part | what the declared types of its functions leave open. A part is made again when its hash changes |
| roots | index | `main` and the decoder of the flags | where liveness starts |
| buckets, blocked, forms | index | units of each module, members that may not be stamped, types with another representation | whole-program tables |

## How each read is asked for

The names are those of the review of stage 5 (55 questions that a step has about something outside the specialization it works on).

| Read | Recorded as |
|---|---|
| A1, A9 is it live, is it used after inlining | references, `graph.calls` (with `calledHomes`), `live` in the index |
| A2, C9, D3, D5 closures, homes and arities of a member | `members` of the part; answers in `closures` and `graph` rows |
| A3 arity of a member | the row of the member itself (its hash covers it) |
| A4, A10, A11 merge, two symbols with one hash | the state file's step. It runs in full in each build |
| A5, D6 origin and fixed prefix of a member | the text beside each of `members` |
| A6 constructor behind aliases | the state file's step |
| A7 blocked members | `members`; answers in `blocked` |
| A8 constructor shapes in use | the state file (`customs`) |
| B1 type of the callee | `before` references; answer in the `source` offer |
| B2 to B4, B6 representation of a type | `erasures`; answers in `erased`, `nullable`, `tagged`; chosen from the constructors in the state file. The types of the `case` trees (`tested`) are among those of the expressions, so `erasures` has them, and the null word of a type is in what is compared for it (`form`): `test/incremental/small/null-word-depth` |
| B5 which constructor | `before` references; `ctor` in the `adds` row |
| C1 to C3, C8 body, loop, arity, constructor | `before` references, also of copied bodies; the `inline` offer |
| C4, D10, E1, E2 name and global | part of the name that is asked for |
| C5 call cycle | `graph.calls` of the index |
| C6, E12 main | a setting of the program: the entry point is in the key of the index |
| C7 next number | nothing: numbers are in no row |
| D1, D2, D9, D11, D13 stage split, callee, parameters, forwarder, kind of function | `inlined` references; the `optimize` and `emit` offers |
| D4, D7, D8 all specializations of a global | `members` and `fits`: the origin of a partial application or a function names its global; answers in the index, whose rows have their global and what they show of their arity, and in the type of the `source` row |
| D12 is there any singleton member | the whole index |
| D14 users of a hoisted constant | references of the index |
| D15 purity | no facts with full hoisting |
| E3, E4, E6 signature, body, constructor | what the slices of the unit have something of (`Slices.UnitSlices.reached`): the `final` references, and `through` of the part for those that are only in bodies that the unit copies, at any depth; the `emit` offer |
| E5 symbol of a closure | in the slice of the unit |
| E7 to E11 chains | `chain` rows of the index. The slice hash has what the unit saw |
| E13 layout | `layouts` and one hash of them: every type whose layout is in a slice, also the types that only the entries of others have, and the custom types in the arguments and the result of a function type in a slice, whose layouts the digest of that type has (`Assemble.layoutsIn`, by the rule of `Slices.typeDigest`). What is compared for a type is its form, its constructors after erasure and as declared, and whether it is erased: all that `Slices.layoutHash` has (`Types.hashesOf`) |
| E14 units of a module | `buckets` |

What code generation asks for comes from the walk that makes the slice, and never from a second one. The key of the unit rests on that walk. A list of asks
made another way can stop earlier: bytes fusion copies the body of an encoder, and the bodies that this one calls. When the asks had only the references of the
part itself, a change two calls down changed the unit and no ask of it (`test/incremental/small/fusion-two-steps`, `fusion-type-below`).

D4, D7 and D8 are asked of a global, not of a specialization. A new specialization of a global can change their answer, although no part refers to
it. Nearly every build after an edit has a new specialization of `identity`, `(::)` or `List.map`, and hundreds of parts have values that stand for these. So
the prediction looks at what the two readers of the table use of it, for each global of which a specialization came, went or shows global optimization
something else:

- `MemberArity` uses the arities of all specializations together (`shows` in the index). When this set changes, all parts join that have the global as the
  origin of a member (`Predict.membersOfGlobals`).
- `AbiCloning` looks for the one specialization that has the type of the callee, apart from annotations, and turns away types that pass functions. It does so only for a
  local variable that is called or passed on. So a part joins only when it has a local variable of a type with that member alone in its lambda set, and with the same
  arguments and result once wrappers are erased (`fits` in the segment of the part, `Gather.valueTypes`, `Shapes`). A type with a type variable fits all.

The case `r4-origin-gains` tests this in both directions, and `instance-elsewhere` that no other part joins.

## The prediction

`Predict` finds the parts that an edit changes, without looking at the new facts of any other part. A part is made again when it _joins_:

1. **At the start** (`Predict.start`), from the last index and what this build knows before any late pass:

   | Reason | A part joins when |
   |---|---|
   | `changed` | a specialization in it has another record in the state file |
   | `moved` | one of its specializations belongs to another module now. Both parts join: the comparison of the state files keeps the old place and the new one of a specialization (`StateChanges.Changes.symbols`), also when only an import changed (`test/incremental/small/import-moves-dead`, `import-moves-changed`) |
   | `new` | a specialization goes there that the index does not know |
   | `unnamed` | it has a specialization of a global for which the state file could not name one |
   | `homeTypes` | the declared type of one of its functions leaves something else open |
   | `type`, `layout` | something else was chosen for a type that it asks for, or the type has another layout |
   | `origin`, `blocked` | a member that it asks for stands for something else, or may be stamped now and not before |
| `no-place` | it asks for something that has no place in the lists of its segment (`lost`) |

2. **In each round** (`Predict.step`) the parts that joined get new facts, and these are compared with the old ones. What the whole program says is solved again
   from its start, with the new rows in place of the old (`Program`). More parts join:

   | Reason | A part joins when |
   |---|---|
   | `early`, `late` | it asks for a specialization that offers something else to the steps up to the inliner, or to those after it, or that is in another part now |
   | `member` | it asks for a member of which the program says something else, or that stands for a global whose arity changed (D4) |
   | `fits` | it has a value that stands for a global, of a type that fits a specialization which came, went or changed (D7, D8) |
   | `lambda` | it has the specialization that is made for a lambda alone (`LambdaHomeRun`), and that comes or goes, or its code can be other than before |
   | `live`, `loops` | one of its own specializations is in the program now and was not, or the reverse; the same for a cycle of calls |
   | `loops-asked` | it asks for one that is in a cycle of calls now, or no longer |
   | `fused-asked` | it asks, after inlining, for one that is now in a cycle of the edges along which code generation copies bodies (`Program.fused`), or no longer: whoever copied its body, or would now |
   | `decided`, `decided-asked` | code generation decides something else for one of its own, or for one it asks for |
   | `buckets` | the number of units of its module changed |
   | `unknown` | something that is in the program has no facts, and this part is where it belongs |

**A member of which another specialization says the same has not changed.** The tables of the whole program keep of some entries only that a specialization
says this: the numbers of parameters of the closures that carry a member, that a member has a copied closure and no home, that a lambda has no home because
of one of its holders. A new specialization that says it once more changes nothing (`Rows.absorbs`; `Program.answeredDifferently` gives such members apart,
as `doubts`). It has to be shown: a specialization that is the same in both programs must have an entry that makes the new or the lost one redundant. Its
rows are in the file of its part, so between the two halves of the step (`Predict.compare`, `Predict.stepWith`) the run reads the files that can show it
(`Predict.wants`), a bounded number for each member and for the round (`witnessFiles`). A member that this does not settle, for a file that cannot be read
too, has changed, and the parts that ask for it join.

It ends when no part joins. What is missing counts as changed, never as the same: a type or a member that a part asks for and that the lists cannot
name is counted and makes the part join (`Assemble.asksOf` and `placed` count it in `lost` of the part), and a type that no table has counts as changed when a table gets it.

The build gives up, and makes everything, for one of these reasons only: `too-many` (the specializations looked at are more than half of the program),
`nothing-new` (a round adds no part, and something that should be settled is not), `fifth-round`, `two-forms`, `untrusted-<what>` (a row or a file cannot
be read or does not belong to this program; `untrusted-rows` for rows). The build that leaves work out has the same list, with those of its own steps
("The build that leaves work out"). `two-forms` is found here when one specialization is in two parts. That one value has two representations is found by the step that chooses
them (`RepresentationChoice.conflicts`), which reads the rows `adds` of all specializations.

The new facts of a part come from one function, `PredictRun.freshFrom`. With `predict` it takes them from the finished build. A build that leaves work
out runs the passes on these parts there, which is what the partial run does.

## The partial run

With `names.facts` at `partial`, `PartialRun` makes the parts that an edit changes without the rest of the program, as a build that leaves work out
will, and the full build that follows in the same process says whether it was right. It runs before the representation phase of the full build, on
the graph as the monomorphizer left it, and has tables of its own: nothing that the full build makes exists yet.

**The start** (`PartialRun.start`) has the index of the last build (`PredictRun.before`), gives each row of the index the SpecIds
of this build, by names, and puts the specializations that a later step of the last build made (lambda homes, split-off and hoisted constants,
forwarders) after those of the monomorphizer. A row that names a specialization which this build does not have is left out, and its part joins
(`unreadable`): before a round for the rows that were read by then (`PartialRun.prepared`), and at the end of a round for rows that a step
asked for in its middle, when they are those of a specialization that holds a member of a lambda set whose closures the step needs
(`PartialRun.toLoad`; corpus case `random-30011`). No file of a part is read at the start. A round reads the files of the parts that have joined, and of the parts that hold a
specialization whose rows a step needs (`PartialRun.reading`): those that the round's own nodes refer to, what their bodies name and what the bodies
of these name (`followsAhead`), and anything that a step then asks for and does not have, with what its body names (`readingMore`, `followsOnDemand`).
Without that bound an edit of a function that reaches much of the program read the rows of nearly all of it.

**A round** (`PartialRun.rounds`) has the parts that have joined so far. Its _own_ specializations are those of these parts, those that the last
build has no row of, and those that a step of the round makes. For these the round has the nodes. It also has the nodes of a _ring_: the
specializations of other parts from whose nodes a step makes one of the round's own (a specialization that is made for a lambda alone, a split-off or
hoisted constant, a forwarder: the index says who names each), and the holders of lambdas that a step asks for. These are found before the first step
(`PartialRun.opening` runs the step of the homes ahead, for what it misses only), since a round that finds one missing ends. What the passes make
of a ring node is not kept, and what is asked of it is answered from its stored rows, as for every other specialization that is not the round's own
(`GivenRows.Beside`). Then, from the start each time and with nothing kept from the round before:

1. the rows of the source, the choice of the representations over the stored `source` rows and the fresh ones, the representation, the homes of lambdas.
   That no value is held in two forms is checked here for the uses that one of the round's own is a side of (`Steps.representationBeside`). The build that
   made the rows checked the others, with its forms; when the last round chose another form for a type than that build (`Assemble.sameForms`), all are
   checked once, after the last round and before the output (`PartialRun.otherForms`; see "Two checks on forms" below);
2. the inliner and the known constructors; the live specializations and the call cycles from the stored references and the fresh ones; the prune;
3. global optimization, the hoisting of constant data;
4. the tables of code generation, with the decisions that follow calls solved over all specializations from rows (`Backend.Beside`), and the slices
   of the units of the joined parts, which give the key of each unit. No unit is generated in a round;
5. the parts, as `Assemble` makes them, and the rows of the index for them.

Two checks on forms, which protect against different faults:

- *The prediction compares what is said of each custom type* (`Predict.again`, the answers `types` and `layouts` of the index). It protects against a
  part that is out of date: the form or the layout of a type changed, and a part that asked for it was not made again. Without it a build that leaves
  work out writes wrong bytes and nothing stops it; the comparison of `partial` finds that.
- *The comparison of every meet* (`PartialRun.otherForms`) protects against a step of the compiler that lost a type, so that one value has two
  different types, whose forms were alike in the last build and are not now. A build of the whole program reports that as an error, and so must this
  one. It says nothing of a part that is out of date: the form follows from the type alone, so the same type has the same form on both sides of a meet,
  however old a row is.

Neither stands in for the other. The comparison of every meet may wait for the last round because a round hands on nothing that it made, no part, no
index and no graph: what the last round compares is all that the result is made from.

The closures that rows name get numbers as the rows are read, and a step that makes a lambda numbers it too. Rows are also read while the steps of a
round run: a step that misses only rows of other parts reads them and runs once more. So the graph of a round numbers its new lambdas a fixed room above
the numbers that are free at its start, and the closures that are read in the round get the numbers in between (`PartialRun.firstLambda`). A round that
would read more closures than the room has ends, and the next one starts above them. Without the room a closure that was read late had the number of a
lambda that the inliner had just made, and the row of the inliner named it by the name of a closure of another function (found by the edit `nl-e5` of
the compiler: the part differed).

**The whole output.** After the round that no part joins after, the run makes the output of the whole program (`PartialRun.finishing`,
`Backend.besideUnits`): one unit loop over all units, in the order of every build. A unit of a part that joined is looked up in the fragment cache under
the key that its slices gave, and generated if it is not there. Every other unit is taken from the cache by the key that the last build stored for
it. The index has that key in the row of the part (`PartRow.unit`), so no file of a part is read for it. Then come the units of the type descriptors, by
the key of the pool, which is made from the types that all units ask for and the layouts of the program as it is now, and the link unit, which is
generated in every build (`Backend.finishUnits`). Nothing of the output is carried over from the last build without a key that says that it is still
right. A unit that the cache does not have under its stored key ends the run with `unit-gone`, a cache that is off or not that of a bundle with
`no-unit-cache`, and a row that the main entry asks for and that was not read is read for one more round.

When no part joins at the start there is a round all the same, with no part, and the whole output after it. A run cannot say that nothing changed
and stop: the units of the type descriptors and the link unit belong to no part (the edit that renames a constructor changes only a type descriptor,
corpus case `pool-rename`; an edit of the ports or of the flags changes the link unit), and the forms of the types are chosen in a round (below).
So an edit after which no part joins costs the start, one round without nodes and the whole output, and not what a build costs that ends early.

A stored row that is wrong does one of two things. What a row says of a specialization for others (an offer, a summary, a signature, a
decision) goes into what the round makes of its own, so the part differs from that of the full build and the check finds it. The rows of liveness (the final references of the others,
what they keep without a reference, the mark of what is in the program) only keep the round's own specializations in the program: with one
missing, an own specialization is dropped, the step that compares the facts sees it gone, and those that refer to it join. Such a fault costs
rounds, or the round limit, and never a part that differs.

A step that asks for something that the round does not have gets `NotLoaded` (`Reads`), with what was asked for. Nothing that such a round made is
used. What was asked for is there in the next round: the node of the holder of a lambda is loaded into the ring, and for anything else the part of the
specialization joins (`not-loaded`). A step never gets a stand-in.

After a round that missed nothing, `Predict.step` compares the fresh facts with the old ones, as the prediction does, and the parts that ask for
something that changed join. The round after has more parts and is made from the start. **So the last round is one run of the passes over the final
set of parts**, and what it read of the others are their stored facts. These are the facts of the full build if no part outside the set changes, which
is what the prediction claims when no part joins any more, and what the check below tests. A decision that can hang on itself is not carried from one
round to the next and not taken from the last build: liveness, call cycles and the decisions of code generation are solved from their start in each
round, over the rows of all specializations.

The run gives up, and the build would make everything, for the reasons of the prediction (`too-many`, `two-forms`, `untrusted-rows`, and `fifth-round`
when parts still wait after the fourth round that made parts), when a round that missed something finds nothing to load and no part to join
(`nothing-new`), after eight rounds of any kind, also under the name `fifth-round`: a round that only loads what was missed makes no parts and
is not counted by the prediction, and when the whole output cannot be made (`unit-gone`, `no-unit-cache`). A part can join here and not in the prediction from the facts of the full build, or the reverse, or in another round: a round sees the fresh
facts of some parts beside the old facts of others, which is a program that never existed, and so does a round of the prediction. Both are counted on
the line `FACTS partialJoined=`. A part that joins without need is made again and comes out as it was.

**The check** (`PartialRun.check`) runs after the full build has written its facts:

- each part of the last round must be the file that the full build wrote: all rows, the hashes of what it offers and of the answers to what it asks, the
  slice hashes, the key of the unit; and the bytes that the round generated for the unit must be those in the fragment cache under that key;
- the rows of the index for the round's own specializations must be those of the full build;
- every part that did not join must have the file that it had, and the rows of the index for its specializations must be those of the last build
  (`keptRowsDiffer`). A part that the full build changed and that did not join is fatal always, whether there was a round or not ("wrongly called
  unchanged"). Only a part that joined without need, or that the prediction from the facts of the full build joined and that came out as it was,
  is counted and not fatal;
- what each part asks of the rest of the program, which is in its segment of the index, must be what the full build wrote for it;
- what the index says of the whole program must be what the run made: the number of units of each module, the blocked members, the open declared
  types, the roots, and the types that did not get the ordinary form (`Assemble.tablesOf`, `tablesDiffer`).

- the whole output must be the bytes that the full build wrote (`outputDiffers`). The units of the parts that joined are compared one by one before
  that, so a difference here is in a unit of the type descriptors, in the link unit, or in which units there are;
- the index that the run put together from the rows of the last index and the rows of its own parts must be the index that the full build wrote,
  list by list, and for the rows of each part by a hash of their bytes (`indexDiffers`).

**"The last round is right by construction" needs a round, and says nothing of what no round makes.** The last round is one run of the passes over the
final set of parts, so its parts are right if what it read of the others is still true. Whether it is still true is what the start and the comparing
steps decide, and they can only see a change that is in something they compare. A change that is in no record of a specialization is not seen by a
step that compares records. The forms of the types are such a change: a constructor more in a type changes the form of the type, and of types that hold
it, and with it the code of every function that builds or reads a value of them, while no record changes. So every round, the first too, chooses
the forms for the program as it is now, from the `source` rows of the specializations that are not its own and the declarations of this build, and
the step that follows the round compares the types and layouts that the parts of the last build asked for with these, and with them the open declared
types, the blocked members and the origins of the members (`Predict.again`, reasons `type`, `layout`, `homeTypes`, `blocked`, `origin`). At the start
only what the monomorphizer made anew is compared (`Predict.startBefore`), and there is always a round. The corpus cases `form-*` and
`null-word-<depth>-*` are edits of this kind. Before that the start took the forms from the last build, the run joined no part, and the check compared
nothing: an edit that added a constructor would have kept the old code of every function that tests for the constructor that was the only one with
fields.

A difference stops the build with a message that starts with `names.facts:` and names the part, the kind of row and the specialization, and says
which of the reads that the part made of specializations of other parts had another answer than the full build has for them (`readsDiffer`), and
what differs first in the index, which has the answers about types, layouts and members (`indexDiffers`). The
file `<output>.partial` lists, for each round, the parts, what was missed, what joined and why, and for the last round each read of a specialization
of another part with the step group that asked (`early`, `late`) and a hash of the answer, and each type, layout and member that a part asked for
with the answer. The lines `FACTS partial=`, `partialRound=` and
`partialJoined=` of `--stats` have the counts and the times of each step: `own` are the specializations that a round made, `ring` those of other
parts whose node it loaded, `nodes` the nodes that went through the passes, `loads` the nodes that the round asked for and did not have. The log holds
the asks that the facts record, which the walks of the passes and of the slices make; it is not a trace of every table lookup.

## The build that leaves work out

With `names.facts` at `skip`, a build whose partial run comes to its end does not make everything: the run stands for the build
(`Generate.monoPipelineFrom`, `FromParts`). Monomorphization, with the state file, and the checks over the whole graph (`Generate.monoChecks`) come
first, as in every build. Then:

1. the partial run, as above, with the units that it generates written to the fragment cache (`Place.write`), and the type descriptors too when the
   key of the pool is not there;
2. the output file, which is the bundle of the whole output of the run (`Backend.writeWhole`);
3. the facts (`Files.writeBack`): the files of the parts of the last round, and then the index, which names them by hash.
   The files of the other parts are those that are there. The index is the one that a build of the whole program would write, byte for byte: the rows
   of a kept part are the bytes that the last index has for it (its segment), copied as they are, and only its row in the head is made anew (its sections of the
   state file as they are now, and the parts that it reads by their places in the new order). They stand beside the fresh rows of the round's parts,
   in the order of the units (`Assemble.indexMerged`). A specialization that no part holds any more has no row. A kept part that reads a part which
   the program has no more, a unit that is both made and kept, or kept rows that name a specialization which went away with a part that was made
   again end the run (`kept-unknown`, `kept-twice`, `kept-dangling`), and the build makes everything. The names in the rows of the kept parts are
   read for that only when a specialization did go away;
4. the sweep of the store, with the entries of all units, parts and the index in the manifest, and then the kept output
   (`Generate.keepOutput`), which is written last and only by a build that succeeded.

A build that is killed between two of these leaves a state file that the index does not name, or an index without the kept output. The next build
then finds `other-state-file` and makes everything, or finds every unit under its stored key and a round with no part. `check-end-early.py`,
`killed-build`, takes back each file that a build wrote, one at a time, and keeps each alone.

**When the build makes everything.** One list, and each is said on the line `FACTS skipped=0 reason=` of `--stats`; `skipped=1` is a build that left
work out. The build then runs the representation, the inliner, global optimization and code generation on the whole program and writes all facts, as
with `on`. It does not run the prediction check, which belongs to `predict` and `partial`. The table is the list: the tests read it
(`test/scripts/facts_reasons.py`), and a build of theirs that gives a word which is not in it fails its case.

| Reason | When |
|---|---|
| `no-index`, `damaged-index`, `no-part`, `damaged-part`, `wrong-part` | a file of the facts is missing, short, damaged, of another format, or not the one that the index names. For a part that is also a file with another label, or with another function at a position than the index has there. The first build of a program says `no-index` |
| `other-state-file`, `other-definitions-file` | the index goes with another state file than the one this build read: a build in between wrote no facts (it failed after the monomorphizer, kept no output, or was killed) |
| `no-state-file`, `damaged-state-file` | the monomorphizer did not work from the state file of the last build |
| `too-many` | the parts that joined have more than `names.factsMost` percent of the specializations |
| `fifth-round` | parts still join after the fourth round that made parts, or after eight rounds of any kind |
| `nothing-new` | a round missed something, and nothing can be loaded for it and no part joins |
| `two-forms`, `untrusted-rows` | a stored row cannot be relied on: one symbol in two parts, a row that cannot be read, a live specialization without its row for code generation |
| `unit-gone`, `no-unit-cache` | the fragment cache does not have a unit under the key that the last build stored for it (a sweep, a store that was removed), or is off |
| `late-check` | a node that the round made is over the stage arity limit. The full build then reports it as a clean build does |
| `kept-unknown`, `kept-twice`, `kept-dangling` | the index cannot be put together from the rows that are kept |
| `representation-failed` | the step that chooses the representations fails on the parts of a round (`what=` has its words). The full build then reports the fault as a clean build does, if it has it too |
| `output-not-kept` | this build keeps no output (`KeptOutput.refusal`, a text output, a store that cannot be opened), and only a build that keeps its output may stand for the next one |
| `no-store` | the store cannot be opened when the run starts |
| `no-rows`, `no-output` | a round ended without the rows of code generation, or the run without an output, and gave no reason of its own. No way to either is known; the words are there so that such a build says something |
| `write-failed` (on the line `written=0`) | a file of the facts could not be written. The index stays the old one, which the next build finds to be of another state file |
| `names-clash`, `no-hash` (on the line `written=0`) | two specializations have one name (`StableNames.checkUnique`), or a type of the facts has no form that is the same in every build (`SpecCodec.badRow`). No facts are written, and the index stays the old one |

Each of these is a value that the run returns, and the run has no step of its own that ends the build. The passes and generators that it shares with
the full build keep their `crash` calls for states that no program should bring about (`Ops.assertStageArity`, for one). Nothing catches such a
crash: the build ends with its message, and the facts and the kept output stay those of the last build.

**When a file of a part is looked at.** A build that leaves work out opens the files of the parts that it needs rows of, and checks each against the
hash that names it when it opens it (`Files.openParts`) or writes it (`Files.writeNamed`). A file of a part that it needs nothing of is not opened.
So a file that was removed or damaged from outside stays, and the new index names it as the last one did, until a build needs it: that build says
`no-part` or `damaged-part`, makes everything, and writes the file again. A unit is looked for under its stored key in every build, so a unit
that is gone is found at once (`unit-gone`). `check-facts-files.py`, `damage with skip`, damages files of each kind in the caches before an edit,
and every file with `--every-file`.

Of a file that it opens the build reads what it needs ("The file of a part"). So the same holds inside a file whose hash is right and whose content
is not: what the build reads is checked where it is read, and what it does not read stays. A head that `open` does not take is `damaged-part`. A
function whose lists or rows cannot be read is left out as one that the build cannot rely on (`Tables.damaged`, with `unreadable lists` or
`unreadable row`), and its part joins (`unreadable`); the part is then read whole, and a file that cannot be is `damaged-part`. The build makes
everything and writes a new file under the hash of the right bytes, which the new index names. No index names the damaged file after that.
`check-facts-files.py`, `damage, sealed`, has these cases.

An error after the monomorphizer is never reported from a run on parts: the run gives up, and the build of the whole program in the same process
finds it and reports it. An error in the monomorphizer of a build that worked from the state file is found once more without it, as before this
setting.

**What is not taken over from the last build.** The units of the type descriptors (by the key of the pool, made from the program as it is), the link
unit (generated in every build), and what the index says of the whole program: the open declared types, the roots, the buckets, the blocked members
and the forms. They are made in every build from the monomorphizer's tables and the rows.

The lines of `--stats`: `FACTS partial=1 gaveUp= rounds= parts= of= specs= ofSpecs= ... startMs= start= roundsMs=` (the run: parts and
specializations that it made, of how many; the times of the start, with the read of the index and the comparison of the state
files), one line `FACTS partialRound=` for each round (`own` the specializations that it made, `ring` those of other parts whose node it loaded,
`nodes` the nodes that went through the passes, `partsRead` and `rowsRead` the files of parts and the rows of specializations that were read up to
then, and the time of each step), `FACTS partialOutput=1 units= replayed= generated= descriptorPool=`, then `FACTS skipped=`, and
`FACTS written=1 parts= partsMade= filesWritten=` for the facts. A run that gives up after a round that missed something says what in
`FACTS partialMissed=<how many> what=`: the table, the specialization with its part and whether the round has it as its own, has its node and has
read its rows, and for a member of a lambda set the specializations that hold it.

### What the check compares

- Every part that was not predicted must have the same file as before. The file has all rows of its specializations and the key of its unit, which covers the
  bytes that are made for it. Its rows in the index must say the same.
- Which specializations are in the program, which are in a cycle of calls, the number of units of each module and all that code generation decides are solved from the rows
  for the whole program, and must be what the build found.

A failure stops the build with "wrongly called unchanged", the part, the kind of row and the name. The line `FACTS predicted=1` of `--stats` has the parts
predicted and those that did change, the specializations looked at, the rounds, the reasons and the times, and for which reasons the parts joined that came
out as they were (`unchangedWhy`), which is what the prediction names too much. After `too-many` and `fifth-round` the prediction goes on, so
that it can still be checked.

### Checks over the whole program

A build that leaves parts out must not leave out a check. These are all checks from the end of monomorphization to the link unit. "Per specialization" means that
one that is not made again has passed the check when it was made, and nothing outside its asks can change the answer. The question for each such
check is whether it reads a declaration or a table that can change while the record of the specialization stays: if it does, it is not per
specialization. The checks on the graph of the monomorphizer have all nodes in every build and run on all of them.

| Check | Needs |
|---|---|
| stage arity limit after monomorphization (`ValidateLimits`) | all nodes of the monomorphizer: runs in each build, before the first late pass (`Generate.monoChecks`) |
| stage arity limit at the end (`ValidateLimits`) | per specialization: it reads the final node alone |
| types of `Dynamic` (`DynamicTypes`), which also writes these types into the node | all nodes of the monomorphizer: runs in each build (`Generate.monoChecks`). It reads the declarations of every type below the type that is used, and such a declaration can change while no record of a specialization does (corpus case `dynamic-type-refused`), so it is not a check per specialization |
| types of ports and flags (`PortTypes`) | the ports, which are part of the program and not of a part: runs in each build |
| kernel functions and managers without an entry in the tables (`KernelVisible.unknownNative`) | all nodes of the monomorphizer: runs in each build (`Generate.monoChecks`) |
| layouts, homes of lambdas, closure staging, forms, pruned graph (`mono.validate`, `repr.validate`) | the full build. With these settings on nothing may be left out |
| two forms of one value (`RepresentationChoice.conflicts`) | all specializations, as the rows `adds` |
| a member of a lambda set without a hash (`LambdaHomeRun.hashOf`) | per specialization: the hash is that of the member's key, which the record of the specialization holding the lambda fixes, and the table of all members is the monomorphizer's, made in every build |
| number of hoisted constants (`maxHoists`) | full hoisting only, for which no facts are kept |
| two hoisted constants under one symbol, a hoisted constant that nothing uses (`CafHoistRun`) | all specializations: the names and references of the index. One symbol in two parts ends the prediction (`two-forms`) |
| two specializations under one symbol (`StableNames.checkUnique`) | all specializations, as the names of the index. No facts are written then (`names-clash`) |
| a specialization without a stable symbol, a closure with two owners (`Backend.checkedRegistry`) | per specialization; the owner of a closure is in its symbol, and the registry is the monomorphizer's, made in every build |
| `$psplit` does not settle (`ParamSplitRun`) | all specializations, as the rows `chain`: solved again from its start |
| one symbol made by two units (`Backend.checkShared`) | all units, as the records of the fragment cache, as today for a unit that is taken from it |
| two types with one key in the type registry | all units, the same |

## Checks

`names.facts` with the value `verify` reads the facts back after they are written. It checks them (`Sound`), makes the tables of all steps from the
rows (`Load`), runs the representation, the inliner, global optimization and code generation a second time from these, and requires the same
bytes. It includes what `predict` does. A field that decides nothing in the program at hand could be read wrong there unseen, so it also writes each row again as it was read
(`Sound.sameRows`) and compares it with the file. It also says whether the facts of the build before could be used (`last=`). A failure stops the build with a message that starts with `names.facts:`.

**The index that is read back is this build's.** The index of an entry point has one place in the store, so another build of the same folder that
ran in the meantime has put its own there. `predict`, `verify` and `partial` each read the index back, and each compares what it reads with the
bytes that this build wrote, by their length and hash (`Files.readIndexOf`). When another index is there, the check says so and compares nothing:
`predicted=0 reason=another-index`, `verified=0 reason=another-index`, `partial=1 compared=0 reason=another-index`. The build then ends as it
would alone, and the other build's facts stay. The files of the parts need no such care: each is found by the hash of its bytes.
`check-facts-files.py`, `at once, held`, stops a build right after it has written its index, runs another from start to end, and lets the first go on.

Rows cannot give everything there: the closure numbers inside a node come from the node itself, and `Sound` lists the hashes that it
cannot check. That warm facts equal clean facts is tested by `--facts` of the three scripts for edits, and damage by `test/scripts/check-facts-files.py`. The random rows of
`RowsTest`, `PartsTest` (the index and its segments) and `UnitFileTest` (the file of a part) test the formats.
