# Monomorphization

Monomorphization turns the linked, typed and still polymorphic program into a closed graph of specializations, one for each global at each concrete type the program uses it at. It exists because Eco's native code stores Int, Float and Char unboxed in heap fields and closures, so every value needs one concrete layout, and a function that works for any type has to become one copy per type. The pass starts from `main` and the synthesized decoder for the program's flags and works through a list of demands, each asking for one global at one type. It types a demand by loading the definition into a fresh, empty store, pinning its type to the demanded one, and running the type checker's own unifier over the body. Every global the body names becomes a further demand, until none is left. Elm's `number` stays open throughout, and the pruning step that ends the pass, which also drops the specializations nothing reaches, closes whatever is still open to Int. The same store carries lambda sets, the record of which functions can reach each place that holds a function, and they form part of a specialization's identity. The pass decides types and the lambda sets that travel with them. How curried functions are grouped into calls, how values are laid out in memory and how kernels are called are left to the passes after it.

## Specialization is type inference run again, once per demand

The type checker has proved the program well typed, but it has not said what each type variable inside a polymorphic body becomes at one particular use. Running the checker's unifier over that one definition, with the demanded type as the first fact, answers exactly that question, by the same rules type checking used.

The unifier works on a union-find store. Each type variable is one point in the store, unifying two types merges their points, and a point can be bound to a type. A per-demand table maps each variable of the definition to its point, so every occurrence of a variable is the same point, and a fact learned anywhere in the body reaches every place the variable appears, whatever order the facts arrive in. That independence from order matters because in Elm concreteness often flows backward, from a consumer to its producer. A list built in one place learns that it holds Floats only where it is later summed into a Float, and a store that merges points handles that direction with no extra machinery.

Each demand gets a fresh store. The demand list already does what instantiation does in the type checker, giving each use of a polymorphic definition its own copy of its variables, so the checker's record of which variables are instantiated where is not needed. A fresh store also makes it impossible for one specialization's facts to bind a variable in another. Under a real unifier such a leak is fatal, because a wrong binding becomes a wrong layout.

## Where the pass sits, and what it is handed

A preparation step runs first. It gives every type variable in the program a number unique across the whole program, gives every source lambda and every function arrow in a type an identity, records which variables the solver constrained to `number` or `comparable`, and synthesizes the flags decoder. The rewrites that run before the pass (alias forwarding, eta expansion to declared arity and an optional inliner) take any identity they create from the same single source. A repeated identity silently puts two function bodies under one member of a lambda set, so the shared source is the only safe way to create one.

The pass needs four things from the front end:

- every node carries its full type, and every global its canonical annotation;
- the solver's union-find roots and variable classes are saved in the cached artifacts, so that a variable's identity and whether it is a `number` come from the solver as data;
- every function arrow in a type is stamped with the solver root it came from, which gives each arrow the identity that lambda sets need;
- kernel types are honest type schemes, because a real unifier rejects shapes that a looser substitution would have absorbed.

Variable identity and class come from the solver rather than from variable names because names collide across modules and type schemes, and deriving the class from a name silently drops `number`.

After the pass come a check that every closure's parameters and captured values fit within the arity limit of one closure stage ([global-optimization.md](global-optimization.md) explains stages), the post-monomorphization inliner, a second prune, and global optimization.

## Why the pass stays narrow

The pass decides types and nothing about representation. It keeps function types curried, one argument at a time, because global optimization owns staging and must be handed the curried shape to regroup. It hands on, for each constructor, a shape that names the constructor and its field types and says nothing about layout, because the MLIR generator computes layout from the type and that shape. Kernel calling conventions belong to the back end. Each of these decisions sits in the pass that owns that representation. A pass that also chose layouts would have to agree with the generator about them, and two owners of one decision drift apart.

## Demands, keys and the registry

A demand is a pair of a global and a concrete type. The registry files each demand under a key and gives each distinct key a dense number. Every reference to a specialization is that number, so the graph is closed: each reference points at an entry that exists. A specialization that refers to itself while it is still being translated just gets its own number back, which is why ordinary recursion terminates. The order in which demands are taken does not change the result, because each store is independent of order and the registry interns by key.

The key compares types up to what code generation can see, so that two specializations that would compile to the same code share one entry. Two rules carry this.

- Every boxed type variable compares equal to every other, whatever its number. A boxed variable is one that nothing in the use fixes, such as the element type of an empty list passed to `List.length`. Each demand mints fresh variables of this kind, and if their numbers entered the key, every demand would split into identical copies.
- An open `number` is keyed exactly like Int. The prune closes every open number to Int anyway, and a Float use always arrives as a bound Float by the time the key is taken, never as an open number. Keying the two alike merges copies that would otherwise be identical.

Both rules are decided at the leaves of the key comparison:

```elm
leafKeyTag : MonoType -> Int
leafKeyTag mt =
    case mt of
        MInt ->
            1

        MFloat ->
            2

        ...

        MVar _ constraint ->
            case constraint of
                CEcoValue ->
                    7

                CNumber ->
                    1

        _ ->
            0
```

From `compiler/src/Compiler/IR/Mono.elm`, used by the key equality `eqKeySpec`. Notice that the variable's number never reaches the key, and that an open number gets Int's tag. Function arrows also compare their lambda-set annotations, described below.

The output types have only two kinds of open variable. One is an undecided `number`, which must never reach code generation. The other is every other variable, including those constrained to `comparable` or `appendable`: their values are always boxed, so the class never changes a layout and needs no defaulting. The class still matters while solving. The store loads such a variable with its class, and the unifier checks it against the same Char, String and List types the type checker uses.

## Typing one demand

A demand taken from the list is a work item, or item. One item is typed in four steps, in this order.

1. The definition's annotation is loaded into the empty store and unified with the demanded type. This unification is strict: a failure means the registry handed the definition a type it cannot have, which is a compiler bug, so the pass crashes and prints both types.
2. The pass walks the body. At calls, branches, records, record updates and tail calls it asserts further equalities, so that context flows into a child before the child is translated. For the same reason a call's lambda-literal arguments are translated after its other arguments: a sibling such as `pure ()` adds its function value to a set the lambda's parameters share only when it is translated, and a lambda read back before that would file the calls in its body at a set missing that value. These connections are best effort: on failure the store rolls back and the variables stay unbound, and therefore boxed. The type checker has already proved the program compatible, so a failure here reflects only a shape the store cannot match, such as an erased kernel signature or two curried shapes that differ, and leaving the variable boxed is correct.
3. Each point is read back into a concrete type. A variable still unresolved becomes an open number if its class is `number`, and a boxed variable otherwise. Reading back never defaults anything.
4. Every global the body references becomes a demand. The facts the item learned about numbers are added to a program-wide table, leaving out the definition's own annotation variables.

The loop that runs these steps over the whole list is short, and its order is the design:

```text
drain s:
  worklist empty:
    dirtyList empty                  -> done
    joinRounds >= maxJoinRounds (100) -> EngineBug
    else worklist := dirtyList; dirtyList := []; joinRounds += 1; drain
  pop SpecializeGlobal specId; processItem specId:
    already done and not dirty       -> skip (stale duplicate)
    (global, type) := Registry.lookupSpecKey specId
    Engine.resetItem                 -- fresh store and per-item memos
    specializeNodeSaturating         -- load annotation, unify strictly with type,
                                     -- translate body; every global reference
                                     -- calls Engine.enqueueSpec (global, zonked type)
    ResolveAccessorValues.rewriteNode; finishNode
  itemAux.pendingFailure set (watchdog trip) -> stop with it
  else drain

enqueueSpec (keyed path) on key K:
  miss                               -> new SpecId, check watchdogs, push on worklist
  hit                                -> return the id; the spec is not touched
  past a spec budget only:
  hit, join changes stored type      -> markDirty (re-run in a drain-end round)
```

Pseudocode of `drain` and `processItem` in `compiler/src/Compiler/Monomorphize/Solver/Monomorphize.elm`, with the enqueue in `MonoSolver/Engine.elm` and the interning in `Monomorphize/Registry.elm`. Notice four things. The reset replaces all per-item state, so nothing typed in one item survives into the next. The demanded type is filed with its open numbers closed to Int, and the item reads exactly that type back, so what an item demands depends on its key and the program and on nothing the pass learned elsewhere. A repeated demand therefore has nothing to add: each specialization is translated once, and the set of specializations is the closure of the seeds under demand, whatever order the list is worked in (MONO_039, MONO_040). Only past a per-global budget on specializations (`maxSpecsPerGlobal`, off by default) do different demands share a key; then a specialization whose stored type widens is marked and re-run in whole rounds once the list is empty. And a watchdog trip is acted on only between items.

## When the consumer decides the type

Ordinary unification covers most backward flow. Two let-bound cases need more, because one let-bound name can be used at several types in one body, while the store has only one point per variable. A let-bound `number` used at both Int and Float is split into one copy per type. A let-bound function, or a value containing lambdas with free variables, is cloned once per type it is used at. Both work body first: the pass translates the body of the let, records each type the name is used at, and then translates the bound expression once per type in a scratch store and renames the uses. The scratch store starts with the types that the function around the let has in this specialization, so a type variable of the outer function is known in the copy too. A value whose type its definition leaves open, such as `{ a = Nothing }`, and names bound by a destructuring are split in the same way (MONO\_051).

Local functions that call each other are split together. Which definitions belong to one group is known since canonicalization, and the typed `Let` nodes carry it (`TOpt.Grouping`). A use of a member in the body or in another member can ask for a new copy, so copies are made until no use asks for another. A group whose types grow for ever has no last copy and is refused by the same rule as polymorphic recursion between top-level functions.

A value's layout must be a pure function of its recorded type. The pass emits its output while it solves, so a value read early in an item can be recorded as boxed and only later learn a concrete type. The place that builds the value and the place that reads it would then pick different slot representations, and no emitted code is correct under that disagreement. The pass prevents it three ways. It connects the types of the two views wherever they meet, for instance at an application, a loop parameter, a record update or the body of a let. It translates the item again when an erased read is bound later in the same item, up to five passes, beyond which the engine reports a bug. And the emitter crashes on a disagreement instead of repairing it, because a repair would only hide the engine bug that caused it.

## `number` stays open until the prune

`number` is decided in exactly one place, the prune that runs once the demand list is empty. As the prune copies the live specializations, it turns every open number into Int, and also every boxed variable that the type checker's number table marks as a number. It then recomputes the constructor shapes from the closed types. A number that survives the close is a crash; a genuinely boxed variable may survive, and stays boxed.

Deciding at the end is what makes Float uses come out right. A Float use typically appears late, at a consumer, so a guess of Int made early is wrong exactly where it matters, and every early guess needs a layer of repair to undo it. Deciding when a point is read back is too early as well, because a later merge in the same item can still make it a number.

When a number meets a boxed variable, the number wins. In `Debug.log "x" (10 + 3)` a number flows into a slot typed for any value. Unifying it toward the boxed variable would type an unboxed integer as a pointer, so the boxed variable is marked as a number instead, and the prune closes it with the rest.

Whether a variable is a number is a fact of one item's store. A static table, built from what the type checker solved, is read when a variable is loaded and never changes; everything else an item learns stays in its store and goes when the store is reset. There used to be a second, program-wide table gathered from what items learned. It was wrong twice over: what it held depended on the order the items had run in, and a number learned for one use of a definition closed another use's boxed variable to Int, so that an erased `List a` became `List Int`. So the same source variable may be a number in one specialization and stay boxed in another (MONO_021, MONO_028).

Closing works by position: it rewrites types in place. It cannot work out a kernel's calling convention again or undo a call that translation made direct. Any decision during translation that commits to a layout must therefore decline when its type still holds an open number. A direct kernel call on a list of open numbers, for example, would declare an integer signature for a list that may turn out to hold Floats.

The prune is also reachability. It keeps only the specializations reachable from `main` over the recorded call edges, and empties the rest without renumbering them.

## Lambda sets are solved in the same store

A lambda set records which function values can reach a place that holds a function. Only the solver engine computes them, and it does so by default. Every function arrow loaded into an item's store carries a slot for its set, and the same unifier that merges types also joins these slots. Reading back turns each slot into an annotation on the function type.

The annotation is part of the key, so two demands that differ only in which functions they pass get separate specializations. That gives a higher-order function one copy per set of callers' functions, which later passes need to prove calls direct. Demands that meet on one key share the specialization and store the join of their annotations. If the join changes the stored type, the specialization is translated again in the rounds shown in the loop above, up to a fixed cap of 100.

Keying on sets adds a source of non-termination of its own, separate from polymorphic recursion. A member that names a lambda is qualified by the specialization that created it, so a specialization can create a member that demands a further specialization, which creates another member, without end. Translation stops that chain by tying each lambda it creates to the matching member already present in the specialization's stored demand, so the same lambda in a recursive specialization stays one member instead of a new one each round, and by naming a captured lambda inside a member's key by its family only, so keys cannot nest without end. [lambda-set-specialization.md](lambda-set-specialization.md) gives the details.

The sets reuse this pass's store because they need exactly the per-arrow typing and unification it already does, and a second analysis would repeat that work. A lambda field in the key beside the type is not used. Unification never fills such a field, so it has to be threaded through every part of the pass and carries nothing; an annotation on the arrow sits where unification already joins it. How members are named, how callee bodies are summarized and what the kernels contribute belong to [lambda-set-specialization.md](lambda-set-specialization.md).

## Polymorphic recursion and the watchdogs

The demand list is finite unless the program uses polymorphic recursion, which legal Elm can express through annotated mutual recursion. Such recursion can grow a type on every round. Types are never widened, so nothing inside the algorithm can bound the growth. The solver engine refuses a program exactly when its demand list has no end (MONO_055).

Whether it has can be read off the definitions, without following the demands. A reference gives each type variable of the definition used a type written over the type variables of the definition around it. Take the variables as the vertices of a graph, with an edge from each variable in such a type to the variable that gets it, and call the edge growing if the variable is inside a larger type. Around a cycle with a growing edge a variable comes back larger each time, so there is no last demand. Without such a cycle a type grows only on the way from one strongly connected part of the graph to the next, a bounded number of times, and there are finitely many types. So the number of times that a type has grown decides nothing: a chain of ten variables, each a list of the one before, grows ten times and stops. A type variable that stands for the other fields of a record needs care, since it has a type for each field. It gets a vertex for each field name of the program. A round that only adds fields then makes no growing edge, and it does end, because a record has one field of a name. A field that a type writes out hides the one of that name that the variable may have, so nothing flows from it there.

The edges come from the engine itself. A definition is translated with a stand-in for each type variable, a type that no program has, and the finished node shows at which types it asks for others. Code that is not there asks for nothing: a local function that nothing uses is left out before this pass, when the typed graph is made, because a copy of it could make a finite program endless. A local value that nothing uses stays, since Elm evaluates it and it may crash or write to the console. The check is made for a definition that has several specializations, and it looks at the definitions that can be on a cycle with it, so most programs never pay for it. If it finds a cycle, or a watchdog trips, the whole program is looked at from its roots. The verdict and the message are then functions of the program, whatever the work order was and whatever came from a state file. Where a type cannot be read the check says nothing, because it must never refuse a finite program.

Two watchdogs are the net under it, for growth that is not of this kind, such as that of lambda sets, and for programs too large to finish: one on the number of specializations created for one global, and one on the size of a demanded type. Only the creation of a specialization is checked, never a repeated demand.

The table of constructor shapes meets the same question for types. It is closed over the fields of the constructors, and a nested data type, which holds itself at ever larger types, has no such closure. A value of such a type is built by code that names its type at every level it has, so the shapes that code needs are those of the types that specializations name. The closure therefore takes no step to a larger instance on a growing circle of declarations (`NestedTypes`), and only what makes values from a description of the type alone, a port, must refuse the type.

A trip is a property of the program, so it is reported to the user and kept distinct from the engine's own bug reports. The solver engine has looked for a growing cycle by then, so it says that the specializations are many and not endless, and names the limit to raise. The substitution engine has no such check, and gives polymorphic recursion as the usual cause. The step that files a demand has no way to return an error, so the trip is recorded on the current item and the list stops before the next item.

After the pass, the staging check confirms that closures stay within the arity limit, so a specialization that multiplies captured values fails with a located error rather than an assertion in the MLIR generator. The layout rule and the single minting of lambda identities have checkers of their own, run on request.

## Two engines and the comparison between them

The pass has two engines. They share everything except how one definition is specialized: preparation, the registry, the prune, the kernel signature rules, the checks and the output form. The solver engine, the default, is the one described above. The substitution engine carries a map from type variables to concrete types down the body and never computes lambda sets. It gives types to the variables of a `let` definition from the uses, so it needs uses that have those same variables. The typed graph gives each use its own type instead, and `Subst.BindingTypes` first puts the type of the binding back at each use, for this engine only. It still loses types in places, so its programs get no cheaper forms of values at all: with only the ordinary form, a value is held alike under two types.

Reusing the type checker's unifier is preferred because the substitution engine amounts to a second, weaker theory of Elm types. It works forward only, depends on the order it meets facts, and fails silently. Most of its machinery retrofits flow from consumer to producer: several kinds of deferred work and several let-scope specialization stacks. A union-find store needs none of this. One fact resolves a whole class of variables, and its record unifier keeps record extensions. The solver engine keeps the worklist, the registry and the translation into the output form, and replaces only the unification.

The substitution engine stays for one reason: it is the oracle for a comparison mode that runs both engines on the same prepared program and fails when their outputs differ. Its programs run on the JVM only, because the native kernels take some `Maybe` types in the nullable form only (MONO_053). Until 2026-12-28 the self-compilation stage that runs the compiler as JavaScript used it to save memory. That stage now runs the solver engine with lambda sets off, which needs less.

The comparison serializes both graphs to a canonical text that erases only what legitimately differs: the numbers of boxed variables and the order of record fields. Structural equality on the graphs would fail on insertion order alone. Lambda sets are off in the solver engine during the comparison, because the substitution engine cannot produce them and every annotation would mismatch. The serializer is written by hand because the compiler is built in optimized mode, where `Debug.toString` is unavailable. A mismatch fails the build; the comparison never falls back, and neither engine's output is built from the other's.

The solver engine is a complete engine beside the substitution engine, not a migration that routes items through the solver one at a time and then deletes the old engine. It is the default, so every build exercises it. It has no fallback, so it cannot quietly hand a hard case to the old engine, and the comparison mode checks it against the oracle. Parity means the same behavior at run time. Byte-identical output is not the test, because the remaining byte differences are unreachable specializations keyed differently, which the prune removes.

A project settings file can select the engine. Where it does not name one, or names one the decoder does not recognize, the build uses the default, the solver engine. An environment variable overrides the file.

## Other ways to reuse the checker

Two other designs reuse the type checker without a store per demand, and neither is used.

Querying a snapshot of the checker's solved state, through a handle on each node, fails for four reasons. The solved union-find has lost the instantiation edges that let-polymorphism needs. Every optimizer pass has to preserve the handles, and nodes the compiler synthesizes have none. A fallback to substitution returns for the cases the snapshot cannot answer. And the snapshot covers one module, while monomorphization is whole program. Its central idea, that the solver's roots are the identity of a type variable, is the one the preparation step uses.

Solving the original constraints again for each specialization is more machinery than the job needs. The constraints do not map onto the optimized program's nodes, such as decision trees, ports and synthesized nodes, and the equalities the pass needs already follow from the shape of the program.

## Keeping self-compilation affordable

The compiler compiles itself, so the pass's cost on its own source sets the limit. Types are hash-consed, so each distinct type is built once, because self-compilation otherwise builds many times more type nodes than there are distinct types and the collector's cost grows with what survives. Interning compares types with exact equality, never with the key's equality, because the key folds open numbers into Int and erases variable numbers.

The engine's state-passing functions are written as explicit chains of `case` expressions, without monadic combinators. The native back end returns several results in registers only from a function whose every result is a literal tuple, and a combinator chain never is one.

The engine's state records are compiled by Eco itself, and comments in the engine treat 32 fields, the size of the slot-kind bitmap in a record's header, as a hard cap on such a record, so much of the state sits in sub-records. Those comments are stale. A record wider than its header bitmap carries extra kind words after its fields, the compiler and the runtime both accept up to 2047 fields, and end-to-end tests cover records wider than 32. The sub-records do no harm, but the cap is no reason to add more.

## Pruning twice

Both engines create specializations that turn out unreachable, and the post-monomorphization inliner orphans more. Reachability is exact only after the inliner and before global optimization adds references by other routes, so a second prune runs there. It collects edges again from the rewritten bodies and does no closing of numbers. Pruned entries are emptied, never renumbered, because lambda-set members, call edges and later passes all hold specialization numbers.

## Representation passes after the engines

Between the layout check and the post-monomorphization inliner, `Compiler.Pipeline.Steps.representation` may change how values of some custom types are laid out (plans/constructor-representation-levels.md). Each pass is behind a `repr` switch and records what it changed in the graph's `repr` field, which the code generator and the type table read.

- `EraseWrappers` (MONO_031) represents a value of a type with one constructor of one field as its field, as Elm's own `Unbox` optimization and the JS back end do. Each erased constructor's node becomes an identity function at the same SpecId, so every reference stays valid.
- `NullableMaybe` (MONO_033, REP_CONSTANT_003) represents `Just x` as `x` itself where `x` can never be the Empty constant, keeping `Nothing` as Empty, and rewrites each test of `Just` into the negated test of `Nothing`.

Both passes are safe only where every view of a value agrees on its representation, which is a stronger statement than the layout check makes. That is a duty of the engine: it gives every place where a value goes the type the value has there, and never a type variable where the type is known. The passes do not repair a view that disagrees by leaving its type out, because then a line in one module would change the code of all others. `Compiler.Monomorphize.RepresentationMeets` finds every pair of types the graph records for one value: an argument and its parameter, a binding and its use, a branch and its case. If the chosen forms of such a pair differ, the build stops and names the function and the two types (MONO\_052). The one exception is a kernel that only moves a value, whose side of the pair keeps the type variables of its declaration. `Compiler.MonoOpt.KernelVisible` (MONO_032) excludes the types the C++ kernels build or read in the ordinary shape. That follows from the type alone, by the tables in `Compiler.IR.Kernel.Visibility`, and not from the kernels that a program uses. A `Maybe String` is not among them: the kernels build and read it as the string itself (MONO_053). After the inliner, `KnownCtorCase` folds a `case` on a value built by a known constructor in the same function.

## Examples of changes that fit the theory
A change fits when it adds an equality to an item's store, a demand to the list or a check that reports a property of the program, and leaves staging, layout and calling conventions to later passes.

- A construct whose type its consumer decides becomes another equality in the item's store: a connection between two types, or a frame for a loop or an application. Connecting the body of a let to the type of its node, or the record's type to the update's type, has this shape.
- A let-bound value used at several types extends the body-first split: discover the uses, translate once per use in a scratch store, and rename. Local tail-recursive definitions used at several types are split this way, one loop per type.
- A further kind of global, such as another synthesized definition or kernel family, gets a canonical type and enters as an ordinary demand. The registry, the prune and both engines then handle it like any other global, as they handle the flags decoder.
- A change to specialization semantics that both engines share goes into both, and the comparison mode confirms it. The comparison means something only while both engines implement the same rules.
- Anything about which functions can reach a call belongs to [lambda-set-specialization.md](lambda-set-specialization.md).
- Performance work cuts allocation per item: hash-consing, results the back end can return in registers, memoization keyed per global.
- A further limit on growth reports through the engine's error channel as a property of the program, as the watchdogs do, so the user gets advice instead of a compiler bug.

## Examples of changes that would break the theory
- Defaulting a `number` anywhere before the prune, or committing to a layout on a type that still holds an open number. A Float found later in another item cannot then be honored, and the prune's positional close cannot undo the decision. Keep the number open and have the decision decline.
- Comparing or interning types with the key's equality where exact equality is meant. The key folds open numbers into Int and erases variable numbers, so two different types would be treated as one. Use exact equality outside the registry.
- Changing the key to tell apart things the prune merges, such as two boxed variables, or an open number and Int. That splits specializations that compile to identical code. The key is identity up to what code generation can see.
- Letting one item's number fact reach another item, through a table or through a stored type. It closes non-numbers to Int, and the result depends on which item ran first. Load from the static table and keep the rest in the item's store.
- Deciding anything by the first, last or smallest specialization, lambda or member number, or reading a table that grows during the pass where the answer changes as it grows. Those numbers follow the work order, and the output may not (MONO_039). Order by a stable key, as `MemberNames` renders it.
- Adding boxing or unboxing shims in the MLIR patterns to repair a layout disagreement. No emitted code is correct under the disagreement, and the shim hides the engine bug. Make every view of the value agree inside the engine.
- Making a best-effort connection strict, which crashes on erased kernel signatures the checker accepted, or making the strict root unification lax, which hides registry bugs. Keep each where its reason applies.
- Falling back to the substitution engine on a hard case. The solver engine has no fallback so that an unhandled construct is a loud error; handle the construct in the solver engine.
- Loosening the comparison's canonical text to hide a mismatch, or letting one engine borrow the other's output. Either makes the comparison meaningless. Find which engine is wrong.
- Raising or disabling a watchdog limit to get past a type that keeps growing, or reporting a trip as a compiler bug. Growth from polymorphic recursion never stops; the fix is in the program. Raise a limit only for a program that really is that large.
- Refusing a program because a type has grown some number of times, or because of the path by which a specialization was met first. Finite programs grow types too, and the path follows the work order.
- Staging, uncurrying, layout or calling-convention choice inside the pass. Each has an owner downstream, and a second owner drifts from the first. Put it in global optimization or the MLIR generator.
- Another kind of deferred work, or another let-scope specialization stack, for a typing problem. That rebuilds the substitution engine's machinery inside the solver engine. Use a store connection or the body-first split.

## References

Parent: [compiler.md](compiler.md). Sibling that runs inside this pass: [lambda-set-specialization.md](lambda-set-specialization.md).

Code:

- `compiler/src/Compiler/Pipeline/Steps.elm`: preparation, the pre-pass rewrites, the pass, its checks, inlining and pruning; `checkMinted`.
- `compiler/src/Compiler/Config.elm`: `MonoConfig`, `LssConfig`, `Config.default` (`EngineSolver`) and `monoDecoder`, in which a `mono` object without `engine` keeps the default. `compiler/src/Builder/Eco/Config.elm`: the `ECO_MONO_ENGINE=subst|solver|diff` override.
- `compiler/src/Compiler/Monomorphize/Solver/Monomorphize.elm`: the driver (seeds, `drain`, `processItem`, `specializeNodeSaturating`, assembly).
- `compiler/src/Compiler/Monomorphize/Solver/Engine.elm`: engine state `S`, `resetItem`, `enqueueSpec`, the watchdog check, the field-cap comments.
- `compiler/src/Compiler/Monomorphize/Solver/MemberNames.elm`: the stable text of a type or lambda-set member, by which the passes after the drain order and compare. `compiler/src/Compiler/Monomorphize/Solver/StaleCheck.elm`: the test-only check that no demand is stale.
- `compiler/src/Compiler/Monomorphize/Solver/Store.elm`: loading, `unifyStrictS`, `unifyBestEffortS`, `zonkToMono`.
- `compiler/src/Compiler/Monomorphize/Solver/Zonk.elm`: classifying a canonical type into a `MonoType` without a store.
- `compiler/src/Compiler/Monomorphize/Solver/Translate.elm`: translation, `connectTypes`, `demandUnifyRoot`, number and local splitting, kernel signatures, `kernelDevirtShapeOk`.
- `compiler/src/Compiler/Monomorphize/Diff.elm`: the comparison mode.
- `compiler/src/Compiler/IR/Mono/Registry.elm`, `compiler/src/Compiler/Monomorphize/Prune.elm`: interning, joins, `watchdogAdvice`, reachability, `pruneUnreachableSpecs` (number closing) and `pruneAfterInline`.
- `compiler/src/Compiler/Monomorphize/ValidateLimits.elm`, `compiler/src/Compiler/Monomorphize/ValidateLayout.elm`: the post-pass checks.
- `compiler/src/Compiler/IR/Mono.elm`: `MonoType`, `Constraint`, `leafKeyTag`, `eqKeySpec`, `LambdaSetAnno`, `SpecKey`, `CtorShape`.
- `compiler/src/Compiler/Monomorphize/Subst/Specialize.elm`, `compiler/src/Compiler/Monomorphize/Subst/BindingTypes.elm`, `compiler/src/Compiler/Monomorphize/TypeSubst.elm`: the substitution engine.
- `compiler/src/Compiler/Type/Unify.elm`: the unifier shared with the type checker.
- `compiler/CMakeLists.txt`: the self-compilation stage that turns lambda sets off (`ECO_MONO_LSS=0`).

Settings: `mono.engine`, `mono.lss`, `mono.limits`, `mono.validate` (`ECO_VALIDATE_MONO=1`); watchdog limits `mono.limits.specBreadth` (default 50,000 specializations per global) and `mono.limits.specTypeNodes` (default 400,000 type nodes), where 0 disables a check.

Documents: `design_docs/monomorphization/design-recovery.md` and `design_docs/monomorphization/solver-reuse-evaluation.md` hold the design reasoning. Both are stale on the engine, the key and where `number` is defaulted.

Invariants (`design_docs/invariants.csv`): MONO_001, MONO_002, MONO_003, MONO_005, MONO_011, MONO_017, MONO_019 to MONO_025, MONO_028, MONO_029, MONO_030, GOPT_001, GOPT_016, REP_HEAP_001, FORBID_SUPER_NAME_001, LSS_017, LSS_018; the other LSS rows are in [lambda-set-specialization.md](lambda-set-specialization.md).
