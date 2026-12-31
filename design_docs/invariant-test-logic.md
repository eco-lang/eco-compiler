# Invariant Test Logic

This document describes the test logic for each invariant defined in `invariants.csv`.
The invariants.csv file is the definitive source of truth for invariant definitions.

---

## Representation Model Invariants (REP_*)

--
name: Four distinct representation models
phase: cross-phase
invariants: REP_001
ir: All IR representations
logic: Document and verify that ABI, SSA, Heap, and Logical representations are treated independently:
  * ABI: function call boundaries
  * SSA: MLIR operands
  * Heap: runtime object fields
  * Logical: Elm semantics
  * LLVM level (fifth form, below MLIR): every !eco.value is ptr addrspace(1); see REP_LLVM_001/REP_LLVM_002
  Assert no code assumes rules from one model apply to another without explicit invariant reference.
inputs: Code review and cross-phase tests (definitional; no checker exists, which is why the row is `documented`)
oracle: Representation decisions are always justified by the correct model's invariants.
--
--
name: ABI boundary uses only Int, Float, Char as primitives
phase: cross-phase
invariants: REP_ABI_001
ir: Function signatures at call boundaries
logic: For all function call boundaries (kernel and compiled):
  * Assert only Int (i64), Float (f64), and Char (i32) are passed/returned as primitive MLIR types.
  * Assert Bool and all other Elm values cross as !eco.value.
inputs: MLIR function signatures and call sites
oracle: No Bool (i1) or other non-{Int,Float,Char} primitives at ABI boundaries.
--
--
name: ABI and heap representations are independent
phase: cross-phase
invariants: REP_ABI_002
ir: ABI signatures vs heap layouts
logic: Verify that ABI representation does not imply heap field representation:
  * A value passed as i64 at ABI may be stored boxed or unboxed in heap fields.
  * Layout metadata (not ABI) determines heap storage.
inputs: Programs with mixed representations
oracle: No code path assumes ABI type implies heap layout.
--
--
name: SSA operand types for primitives
phase: cross-phase
invariants: REP_SSA_001
ir: MLIR SSA operands
logic: Assert SSA operands use immediate types only for Int (i64), Float (f64), Char (i32) and Bool (i1):
  * Every Bool SSA value inside a function body is i1 (Bool literals are `arith.constant i1`, Expr); it is boxed only at heap, closure and call boundaries (CGEN_009).
  * All other Elm values are !eco.value in SSA.
  * SSA representation is independent of heap layout and ABI.
inputs: Generated MLIR modules
oracle: Only Int/Float/Char/Bool have immediate SSA types (i64/f64/i32/i1); all others are !eco.value. An `eco.case` with `case_kind` bool has an i1 scrutinee; no i1 reaches a boxed boundary.
tests: compiler/tests/TestLogic/Generate/CodeGen/BoxingValidationTest.elm, compiler/tests/TestLogic/Generate/CodeGen/CaseScrutineeTypeTest.elm, compiler/tests/TestLogic/Generate/CodeGen/BooleanConstantsTest.elm
--
--
name: Heap layout determined by layout metadata
phase: runtime heap
invariants: REP_HEAP_001
ir: Heap objects and layout structures
logic: Verify heap field representation is determined solely by RecordLayout, TupleLayout, CtorLayout:
  * Layouts are computed in MLIR codegen as a pure function of the type (`Types.computeRecordLayout`, `computeTupleLayout`, `computeCtorLayout`); monomorphization supplies only the graph's `ctorShapes`.
  * Each `eco.construct.custom`'s `size` and `slot_kinds` equal `computeCtorLayout` of the matching ctor shape; each projection's result type matches the heap layout.
  * Heap layout is independent of ABI and SSA representation.
inputs: Monomorphized graphs and the MLIR generated from them
oracle: Heap layouts match the computed metadata; no implicit assumptions from other representations.
tests: compiler/tests/TestLogic/Generate/CodeGen/CtorLayoutConsistencyTest.elm, compiler/tests/TestLogic/Generate/CodeGen/ProjectionHeapLayoutConsistencyTest.elm, compiler/tests/TestLogic/Generate/MonoLayoutIntegrityTest.elm
--
--
name: Heap unboxing determined by bitmap
phase: runtime heap
invariants: REP_HEAP_002
ir: Heap objects with unboxed fields
logic: For heap objects with unboxed fields:
  * Unboxing occurs only when layout bitmap marks the slot as unboxed.
  * GC and debug logic rely exclusively on unboxed bitmap or HPointer constant bits.
inputs: Runtime heap tests with mixed boxed/unboxed fields
oracle: Bitmap is the sole source of truth for field boxing status.
--
--
name: Projection from heap yields correct SSA types
phase: cross-phase
invariants: REP_BOUNDARY_001
ir: eco.project ops
logic: For projection from heap objects into SSA:
  * If heap layout bitmap indicates unboxed field → produce immediate MLIR operand.
  * Otherwise → produce !eco.value.
inputs: MLIR with projection ops
oracle: Projection result types match heap layout bitmap.
--
--
name: Construction sets bitmaps from SSA types
phase: cross-phase
invariants: REP_BOUNDARY_002
ir: eco.construct ops
logic: For construction of heap objects from SSA values:
  * Unboxed bitmaps are set based solely on SSA operand MLIR types (i64, f64, i32).
  * Runtime layout must match the bitmap exactly.
inputs: MLIR construct ops and runtime layouts
oracle: Bitmap matches SSA operand types; runtime layout is consistent.
--
--
name: Projection result types match heap field layout metadata
phase: cross-phase
invariants: REP_BOUNDARY_003
ir: eco.project ops (eco.project.list_head, eco.project.tuple2, eco.project.record, eco.project.custom)
logic: For every eco.project operation that reads a heap field, the MLIR result type must
  match the field's heap layout as determined by layout metadata. This is a cross-phase
  invariant (similar to XPHASE_010/XPHASE_011) that checks consistency between
  MonoGraph layout decisions and generated MLIR.

  Inputs:
  * MonoGraph after GlobalOpt — provides layout metadata (RecordLayout, TupleLayout,
    CtorLayout, list element layout) including unboxed bitmaps for fields.
  * Generated MLIR for the same program — provides eco.project ops with result types.

  Steps:
  1. Collect layout metadata from MonoGraph.
     Build maps:
       FieldLayout = { monoType : MonoType, isUnboxed : Bool }
       RecordLayouts = Dict String (List FieldLayout)   -- keyed by record name or canonical type
       CtorLayouts = Dict String (List FieldLayout)     -- keyed by ctor (module+name+arity) or custom type+tag
     For list element layout:
       Derive "element is unboxed" (MInt/MFloat specializations) vs "boxed" from the
       specialized MonoType of monomorphized List helpers (List.foldl, List.foldr, List.map, etc.)
       and the flag used to decide head_unboxed in MLIR generation.

  2. Parse/inspect MLIR.
     Use existing MLIR AST inspection utilities (same as CGEN_037, CGEN_040, etc.) to
     traverse all func.func ops. For each function, walk all ops in its body. When a
     projection op is found (eco.project.list_head, eco.project.tuple2, eco.project.record,
     eco.project.custom), record:
       { opKind : ProjectKind
       , resultType : MlirType
       , fieldIndex : Maybe Int
       , contextFuncName : String
       }

  3. For each recorded projection, compute expected layout.
     List head:
       Identify the element type for this list helper by mapping the func.func name back
       to a Mono SpecId and reading its result/parameter MonoType, or using a simpler
       heuristic: only enforce inside known library helpers (List_foldl_*, List_foldr_*, etc.)
       where the element type is known from the specialization key.
       From that element type and the list-specialization policy, compute:
         elemLayout = { monoType : MonoType, isUnboxed : Bool }
         expectedType =
           if elemLayout.isUnboxed then monoPrimitiveToMlir elemLayout.monoType  -- i64/f64/etc.
           else Types.ecoValue                                                   -- !eco.value
     Tuple / record / custom field:
       Use fieldIndex and the base type (known from the enclosing function's MonoType or
       from the constructor/record name) to look up FieldLayout in the layout maps.
       Compute expectedType:
         isUnboxed == True → primitive MLIR type from monoType
         otherwise → !eco.value

  4. Check result type matches expectation.
     For each projection, compare resultType (as seen in MLIR) to expectedType. If they
     differ, emit a test failure:
       "eco.project.list_head in function List_foldl_$_11 returns !eco.value,
        but element layout is unboxed MInt → expected i64."
inputs: MonoGraph after GlobalOpt + generated MLIR for the same program
oracle: Every eco.project result type matches the field's heap layout metadata —
  unboxed primitives (MInt, MFloat, MChar) yield immediate MLIR types (i64, f64, i32),
  boxed fields yield !eco.value. Any mismatch is an internal compiler bug.
--
--
name: Closure capture follows SSA rules with Bool normalization
phase: cross-phase
invariants: REP_CLOSURE_001
ir: Closure capture and PAP ops
logic: Closure objects capture values using SSA representation rules:
  * Only immediate operands (i64, f64, i32) are stored in unboxed fields.
  * Bool (i1) and all other values are stored as !eco.value.
  * Unboxed bitmaps must exactly match captured operand MLIR types after normalization.
inputs: MLIR with eco.papCreate and closure capture
oracle: No i1 in closure capture; bitmaps match normalized SSA types.
--
--
name: Closure application preserves captured representation
phase: cross-phase
invariants: REP_CLOSURE_002
ir: eco.papExtend ops
logic: Verify captured value representation is preserved across partial application:
  * Captured unboxed fields remain unboxed.
  * Captured boxed values remain !eco.value.
  * Bitmap merging is performed by runtime.
inputs: MLIR with partial applications
oracle: No representation change during closure extension.
--
--
name: Well-known constants are embedded HPointers
phase: runtime heap
invariants: REP_CONSTANT_001
ir: Unit, True, False, Nil, Nothing, EmptyString, EmptyRec
logic: Verify these constants:
  * Are represented as HPointer values with nonzero constant bits.
  * Are never heap allocated.
  * GC and debug logic treat them as non-heap.
inputs: Runtime constant handling
oracle: Constants are embedded; no heap allocation for them.
--
--
name: eco.value may be heap pointer or embedded constant
phase: cross-phase
invariants: REP_CONSTANT_002
ir: !eco.value SSA values
logic: Verify codegen, GC, and runtime rely on HPointer constant bits (not pointer range checks) to distinguish heap pointers from embedded constants.
inputs: Runtime pointer classification
oracle: HPointer constant bits are the sole discriminator.
--

---

## Canonicalization Phase (CANON_*)

--
name: Global names are fully qualified
phase: canonicalization
invariants: CANON_001
ir: Canonical AST
logic: For every non-local variable reference (VarForeign, VarKernel, VarCtor, VarOperator, top-level Var), assert its `home` is an `IO.Canonical` referring to a defined module; assert local variables are always `VarLocal` and never carry `home`.
inputs: Canonicalized modules (from source and synthetic Canonical ASTs)
oracle: Environment lookup using `home` must succeed; any global without `home` or any local with `home` fails.
--
--
name: Expression IDs are unique and non-negative
phase: canonicalization
invariants: CANON_002
ir: Canonical AST
logic: Walk all expressions and patterns, collect `ExprInfo.id` values into a map; assert all IDs are >= 0 and no duplicates exist. Also assert that constructors that bypass ID allocation (if any) only produce negative placeholder IDs.
inputs: Canonicalized modules
oracle: No missing or duplicate non-negative IDs; all construction sites observed to call `Ids.allocId` in instrumentation builds.
--
--
name: No duplicate top-level declarations
phase: canonicalization
invariants: CANON_003
ir: Source module -> Canonicalization errors
logic: Generate modules with intentional duplicate value, type, ctor, binop, and export names; run canonicalization and assert it produces `DuplicateDecl`, `DuplicateType`, `DuplicateCtor`, `DuplicateBinop`, or `ExportDuplicate` errors as appropriate. Also generate nested scopes with shadowing to ensure `Shadowing` errors are emitted and correctly localized.
inputs: Source IR modules
oracle: Specific error constructors occur for each duplicate scenario; no module with duplicates canonicalizes successfully.
--
--
name: Imports resolve to valid interfaces
phase: canonicalization
invariants: CANON_004
ir: Source module -> Canonicalization errors
logic: Build interface maps with/without specific modules and exposed symbols. Run `Foreign.createInitialEnv` and canonicalization; verify that:
  * Valid imports resolve and populate the environment.
  * Missing modules yield `ImportNotFound`.
  * Missing exposed values/types/ctors/operators yield `ImportExposingNotFound`.
  * Ambiguous imports between multiple modules produce the corresponding `Ambiguous*` errors.
inputs: Source IR modules plus synthetic interface maps
oracle: Every import reference either resolves uniquely or yields the exact expected error kind.
--
--
name: Dependency SCCs detect recursion correctly
phase: canonicalization
invariants: CANON_005
ir: Canonical module dependency graph
logic: For a variety of modules, build the value dependency graph, run `Graph.stronglyConnComp`, and:
  * Verify SCC grouping matches direct dependencies (unit tests).
  * Create non-terminating recursive definitions and mutually recursive groups; assert canonicalization reports `RecursiveDecl` or `RecursiveLet`.
  * Create legal recursion (e.g. functions using themselves in arguments) and assert they are grouped but not rejected.
inputs: Source IR modules compiled to Canonical
oracle: SCC partitions are deterministic and error classification between legal recursion and non-terminating cycles is correct.
--
--
name: Cached type info for special vars and patterns
phase: canonicalization
invariants: CANON_006
ir: Canonical AST
logic: For nodes VarForeign, VarCtor, VarDebug, VarOperator, and Binop, and patterns PCtor / PatternCtorArg:
  * Assert their cached `Can.Annotation` / `Can.Type` fields are present and consistent with the canonical type environment.
  * Randomly pick such nodes, recompute types via interface lookup, and compare with cached types.
inputs: Canonical AST from real and synthetic modules
oracle: No mismatch between cached types and environment-derived types; missing caches fail the test.
--

---

## Type Checking Phase (TYPE_*)

--
name: Constraints cover all reachable declarations
phase: type checking
invariants: TYPE_001
ir: Canonical module -> Constraint tree
logic: Traverse canonical declarations, effects, expressions, and patterns; mark reachable nodes. After constraint generation (one generator, `Compiler.Type.Constrain.Typed`; the erased entry point only runs it without node tracking), traverse the constraint tree and mark nodes back. Assert every reachable node has corresponding constraints.
inputs: Canonical modules (large plus synthetic edge cases)
oracle: No reachable AST node is missing from constraints; dead/unreachable parts may be exempt by design and documented.
--
--
name: Unification failures become type errors
phase: type checking
invariants: TYPE_002
ir: Constraints -> Solver result
logic: Craft constraints with known conflicting types (e.g., unify Int and String). Run solver and:
  * Assert union-find still satisfies consistency invariants (no inconsistent parents).
  * Assert a `Type.Error` is produced and the final result surfaces as `BadTypes`.
  * Assert there is no path where inconsistencies are silently dropped.
inputs: Synthetic constraint trees and real bad-typed source programs
oracle: Every unification failure corresponds to a recorded error and a failing solve; no inconsistent environment accepted.
--
--
name: NodeTypes map covers all non-negative IDs
phase: type checking
invariants: TYPE_003
ir: NodeTypes / ExprTypes map
logic: After `Solve.runWithIds`, compute the set of all expression/pattern IDs >= 0 that were recorded via NodeIds during constraint generation. Assert:
  * Each such ID exists in NodeTypes with a canonical type.
  * Negative placeholder IDs are absent.
inputs: Type-checked modules with varied size and nested patterns
oracle: Bijective mapping between collected IDs and NodeTypes keys for non-negative IDs.
--
--
name: Occurs check forbids infinite types
phase: type checking
invariants: TYPE_004
ir: Solver unification
logic: Force scenarios where a type variable must unify with a structure containing itself (e.g., `a ~ List a` or recursive record types). Assert `Compiler.Type.Occurs` triggers and the solver records a type error. Verify that no infinite type is present in NodeTypes or final schemes.
inputs: Synthetic constraints and ill-typed source programs
oracle: Infinite-type attempts always yield a type error; inspector utilities never see cyclic type structures.
--
--
name: Rank-based let-polymorphism is enforced
phase: type checking
invariants: TYPE_005
ir: Solver state (ranks and generalization)
logic: Construct nested lets that should or should not generalize (e.g., classic ML rank examples, value restriction style cases). Inspect rank pools:
  * Ensure only variables at the correct rank are quantified.
  * Younger variables are frozen or promoted according to rules.
  * Unsound polymorphism across scopes does not appear in inferred schemes.
inputs: Source IR with polymorphic lets; synthetic solver setups
oracle: Resulting type schemes match expected rank-based polymorphism; attempts to exploit unsound generalization fail.
--
--
name: Annotations are enforced, not ignored
phase: type checking
invariants: TYPE_006
ir: Constraints with annotations
logic: For expressions with explicit annotations:
  * Generate matching and intentionally mismatched annotations.
  * Ensure constraints require equality between annotated and inferred types.
  * Any mismatch must produce a Type.Error (BadTypes) and not be silently coerced.
inputs: Annotated source IR programs
oracle: All valid annotations succeed; all intentional mismatches are rejected with precise error location.
--
--
name: Recorded node variables are constrained
phase: type checking
invariants: TYPE_007
ir: Constraint tree + NodeIds mapping (from constrainWithIds)
logic: After constraint generation via constrainWithIds, for every expression
  ID that was registered via NodeIds.recordNodeVar (Group A expressions):
  * The Group A expression kinds are exactly those dispatched to specialised
    constraint helpers that call recordNodeVar:
      - Can.Int, Can.Negate, Can.Binop, Can.Call, Can.If, Can.Case,
        Can.Access, Can.Update (original Group A with natural result vars)
      - Can.Accessor, Can.List, Can.Tuple, Can.Record, Can.Lambda,
        Can.Let, Can.LetRec, Can.LetDestruct (moved to Group A with
        dedicated wrappers that allocate a flex var and recordNodeVar)
    Group B expressions (Str, Chr, Float, Unit, Shader) use
    constrainGenericWithIdsProg which calls recordSyntheticExprVar instead.
    Those are handled by PostSolve and are NOT in scope for TYPE_007.
  * Run the solver (Solve.runWithIds).
  * Read back the variable's resolved type via toCanTypeBatch (nodeTypes[id]).
  * Assert the resolved type is NOT an unconstrained placeholder:
      - If the enclosing function has an annotation with type variable binders
        {v1, v2, ...}, then nodeTypes[id] may be a bare TVar only if its name
        is one of the declared binders.
      - A bare TVar whose name does not appear in any enclosing annotation's
        binders indicates a solver variable that was recorded but never unified
        with anything — an unconstrained node variable (internal compiler error).
  * The binder environment for a node is the union of:
      - Annotation binders from the enclosing top-level TypedDef (FreeVars) or
        Def (Forall binders from the annotations dict).
      - For unannotated let-bound Defs: let-generalized TVars inferred from
        the full inferred function type — both the body expression's pre-solve
        type AND each argument pattern's pre-solve type in nodeTypes. This makes
        all scheme TVars visible, including those that only appear in parameter
        types (e.g. `a` in an inferred `compose : (a -> b) -> (c -> a) -> c -> b`
        where the body type is just `b`).
      - Type-class variables (number, comparable, appendable, compappend with
        optional digit suffixes) are filtered out globally — they are internal
        solver constraints, never unconstrained node vars.
  * Direct kernel calls (Can.Call where callee is VarKernel) are skipped: their
    result TVars come from kernel function schemes, not from Elm node variables.
    Non-kernel Calls (user-defined functions, higher-order calls, combinators)
    are still checked.
  * For each violating ID, report:
      - The expression kind (Int, Negate, Binop, Call, If, Case, Access, Update)
      - The resolved type (the spurious TVar)
      - The enclosing function name and annotation binders
inputs: StandardTestSuites source modules (especially IfNodeTypeCases, ArrayCases,
  AccessorScopingCases, MaybeResultCases, ControlFlowCases), plus targeted programs
  with:
  * Polymorphic functions whose body is an if expression returning parameterized types
  * Nested if expressions inside polymorphic functions
  * If expressions inside case branches with structured types
  * Functions with multiple type variables where only some appear in the if result
  * Binary operators, function calls, record access, and record updates in
    polymorphic contexts
  * Nested let-bound polymorphic definitions (combinators, foldl, etc.)
  * Kernel function calls in kernel modules
oracle: Every Group A node variable recorded during constraint generation resolves
  to a type that is structurally grounded in the enclosing context — either a
  concrete type, a type variable from an enclosing annotation or let-generalized
  scheme, a type-class variable, or a structured type containing only such
  variables. No spurious free type variables from unconstrained solver variables
  appear in nodeTypes for checked Group A expression IDs.
tests: compiler/tests/TestLogic/Type/NodeVarConstrainedTest.elm
--

---

## Nitpick Phase (NITPICK_*)

--
name: Case expressions are exhaustive
phase: nitpick
invariants: NITPICK_001
ir: Canonical case expressions
logic: After Nitpick phase:
  * Assert all possible values of scrutinee type are covered by at least one pattern.
  * Generate cases with missing patterns; verify `InexhaustivePatterns` errors are reported.
  * Downstream phases can assume case expressions always match exactly one alternative.
inputs: Canonical modules with case expressions
oracle: Missing patterns are reported; exhaustive cases pass.
--

---

## Post-Solve Phase (POST_*)

--
name: Remaining Group B expressions (Str, Chr, Float, Unit) get structural types
phase: post-solve
invariants: POST_001
ir: PostSolve NodeTypes
logic: Identify remaining Group B expressions (Str, Chr, Float, Unit) whose pre-PostSolve solver types include unconstrained synthetic variables. After PostSolve:
  * Assert those entries are replaced with concrete `Can.Type` structures.
  * Most expression forms (List, Tuple, Record, Lambda, Accessor, Let/LetRec/LetDestruct)
    are now Group A with solver-owned types and do not need structural repair.
inputs: TypedCanonical + pre-/post-PostSolve NodeTypes snapshots + syntheticExprIds from constraint generation
oracle: No remaining Group B expression retains an unconstrained synthetic var.
tests: compiler/tests/TestLogic/Type/PostSolve/PostSolveGroupBStructuralTypesTest.elm
--
--
name: Kernel function types inferred from usage
phase: post-solve
invariants: POST_002
ir: KernelTypeEnv
logic: Build modules with kernel alias definitions referencing `VarKernel` and various usage forms (calls, ctors, binops, case branches). Run PostSolve and:
  * Verify the seeding from aliases.
  * Trace first-usage-wins scheme-to-type unification and confirm the resulting `KernelTypeEnv` matches the observed usage patterns.
inputs: Canonical modules with kernels; synthetic kernel-heavy modules
oracle: Each (home, name) kernel pair has a consistent canonical function type; conflicting usages surface as bugs, not silent merges.
--
--
name: No unconstrained synthetic variables remain after PostSolve
phase: post-solve
invariants: POST_003
ir: Fixed NodeTypes
logic: Scan NodeTypes for non-kernel expressions after PostSolve:
  * Assert all types contain no unconstrained synthetic vars.
  * For any placeholder kind that remain by design (kernel-related), assert they're limited to kernel expressions.
  * Use syntheticExprIds from constraint generation to identify which TVars were solver-allocated placeholders.
inputs: PostSolve NodeTypes maps from many modules + syntheticExprIds from constraint generation
oracle: NodeTypes is fully concrete for non-kernel expressions; any remaining synthetic variables are flagged as a violation.
tests: compiler/tests/TestLogic/Type/PostSolve/PostSolveNoSyntheticHolesTest.elm
--
--
name: PostSolve is deterministic for remaining Group B (Str, Chr, Float, Unit) and kernels
phase: post-solve
invariants: POST_004
ir: NodeTypes + KernelTypeEnv
logic: Given the same canonical module and initial solver-produced NodeTypes:
  * Run PostSolve multiple times and on different machines/build variants.
  * Assert the resulting fixed NodeTypes and KernelTypeEnv are byte-for-byte identical (or structurally equal).
inputs: Saved canonical + pre-PostSolve NodeTypes; replay tests
oracle: No nondeterminism in PostSolve outputs; hashed summaries remain stable across runs.
--
--
name: PostSolve does not rewrite solver-structured node types
phase: post-solve
invariants: POST_005
ir: Solver NodeTypes (pre-PostSolve) vs PostSolve NodeTypes (post-PostSolve)
logic:
  * Run Solve.runWithIds to obtain nodeTypesPre.
  * Run PostSolve.postSolve to obtain nodeTypesPost.
  * Traverse the canonical module to classify node ids (VarKernel, Accessor, other).
  * For each node id >= 0 that is not VarKernel:
      - if nodeTypesPre[id] is NOT a bare TVar, assert nodeTypesPost[id] is alpha-equivalent to nodeTypesPre[id].
inputs: Canonical module + (annotations, nodeTypesPre) + nodeTypesPost
oracle: PostSolve only fills placeholder TVars; it never changes already-structured solver types.
tests: compiler/tests/TestLogic/Type/PostSolve/PostSolveNonRegressionInvariantsTest.elm
--
--
name: PostSolve does not introduce new free type variables
phase: post-solve
invariants: POST_006
ir: Solver NodeTypes (pre-PostSolve) vs PostSolve NodeTypes (post-PostSolve)
logic:
  * Using the same nodeTypesPre/nodeTypesPost:
  * For each node id >= 0 that is neither VarKernel nor Accessor:
      - compute freeVars(preType) and freeVars(postType)
      - assert freeVars(postType) ⊆ freeVars(preType)
inputs: Canonical module + nodeTypesPre + nodeTypesPost
oracle: PostSolve cannot make a node more polymorphic than what the solver inferred.
tests: compiler/tests/TestLogic/Type/PostSolve/PostSolveNonRegressionInvariantsTest.elm
--
--
name: Lambdas always get concrete structural function types
phase: post-solve
invariants: POST_007
ir: PostSolve NodeTypes + Canonical AST (Lambda expressions)
logic:
  * Walk the canonical AST to find all Lambda expression nodes.
  * For each Lambda node with expression ID `id`:
      - Look up its post-PostSolve type in nodeTypesPost[id].
      - Assert the type exists (not missing).
      - Assert the type is a TLambda chain (not a bare TVar or non-function shape).
      - Recompute the expected structural type:
          * Get each pattern's type from nodeTypesPost via pattern IDs.
          * Get the body's type from nodeTypesPost via body expression ID.
          * Build curried function type: List.foldr TLambda bodyType argTypes.
      - Assert the stored post type is bijectively alpha-equivalent to the recomputed
        structural type. Bijective alpha-equivalence requires that TVars form a
        consistent 1-to-1 mapping (forward and reverse) between the two types,
        not just that any TVar matches any other TVar.
inputs: Canonical module + nodeTypesPost (from PostSolve)
oracle: Every lambda expression has a concrete TLambda chain type that matches
  its structural composition from argument pattern types and body type. No lambda
  remains as a bare TVar or has a non-function shape after PostSolve. TVars at
  corresponding positions must form a consistent bijective renaming.
tests: compiler/tests/TestLogic/Type/PostSolve/PostSolveLambdaStructuralTypesTest.elm
--
--
name: Lambda free vars are a subset of surrounding context vars
phase: post-solve
invariants: POST_008
ir: PostSolve NodeTypes + Canonical AST (Lambda expressions) + pre-PostSolve NodeTypes + annotations
logic:
  * Walk the canonical AST to find all Lambda expression nodes, tracking the
    enclosing definition name for each node.
  * For each Lambda node with expression ID `id`:
      - Compute freeVars(postType) from nodeTypesPost[id].
      - Compute contextVars: the set of type variables available in the surrounding
        solver environment, derived from (in priority order):
          1. freeVars(preType) from nodeTypesPre[id] if it exists.
             If preType is a bare TVar, treat the var name itself as context.
          2. If no preType exists (lambda without solver type), use the enclosing definition's
             annotation: extract quantified vars from `Forall freeVars _`.
          3. If neither is available, contextVars is empty (any post var is a violation).
      - Assert freeVars(postType) ⊆ contextVars.
      - Any free type variable in the post type that is not in the context represents
        an unconstrained lambda-local type variable introduced by PostSolve, which
        violates the invariant.
inputs: Canonical module + nodeTypesPre + nodeTypesPost + annotations
oracle: PostSolve does not introduce new unconstrained lambda-local type variables;
  all lambda polymorphism originates from the main solver. Any TVar in a lambda's
  post type must trace back to the solver's pre type or enclosing annotated scheme.
  Lambdas are now Group A (solver-owned), so they should always have pre-types.
  Any lambda without a pre-type is checked against the enclosing definition's
  annotation scope, not given a blanket pass.
tests: compiler/tests/TestLogic/Type/PostSolve/PostSolveLambdaContextVarsTest.elm
--
--
name: PostSolve placeholder TVars do not appear in function positions
phase: post-solve
invariants: POST_009
ir: PostSolve NodeTypes (all non-kernel expressions) + annotations
logic:
  * For every non-negative, non-kernel node ID in nodeTypesPost:
      - Collect TVars in function positions (within TLambda components) of the post type.
      - Compute legitimate vars for THIS node (per-node, not global):
          1. If the node has a pre-type in nodeTypesPre, its free vars are legitimate.
          2. If the node has no pre-type (remaining Group B), use the enclosing definition's
             annotation vars (quantified vars from `Forall freeVars _`).
          3. If neither is available, legitimate set is empty.
      - Report a violation if any function-position TVar is not in the legitimate set.
  * "Function position" means any position within a TLambda argument or result type,
    including nested TLambda chains. This ensures that all function types visible
    to TypedCanonical, TypedOptimized, and monomorphization are expressed solely
    in terms of solver- or annotation-derived type variables.
inputs: Canonical module + nodeTypesPre + nodeTypesPost + annotations
oracle: No PostSolve-generated placeholder TVars survive in function positions
  of any non-kernel expression type. All function types use only solver/annotation-derived
  type variables. The check is per-node scoped, not module-global.
tests: compiler/tests/TestLogic/Type/PostSolve/PostSolvePlaceholderVarsTest.elm
--
--
name: All node type TVars come from enclosing type schemes
phase: post-solve
invariants: POST_010
ir: PostSolve NodeTypes (pre and post) + Canonical AST + annotations
logic:
  * Walk the canonical AST, tracking a set EnvTVars of legitimate type variables
    for each expression node. EnvTVars(i) is the union of three sources:

    1. **Annotation binders** — from the stack of enclosing type schemes:
        - Top-level TypedDef: FreeVars from the definition (rigids from annotation)
        - Top-level Def: quantified vars from annotations dict (solver-inferred scheme)
        - Let-bound TypedDef: FreeVars from the definition
        - Let-bound Def: quantified vars from annotations dict if present

    2. **Inferred full function type for unannotated let-bound defs** — when a
       let-bound Def has no entry in the annotations dict (the solver generalised
       it internally via CLet but the result is not in the output annotations),
       collect FreeTVars from BOTH the body expression's pre-PostSolve type AND
       all argument pattern pre-PostSolve types. This reconstructs the full
       inferred function type (arg types + body type) and captures all
       let-generalised TVars — including those that only appear in parameter
       positions (e.g. `a` in an inferred `foldl : (a -> b -> b) -> b -> List a -> b`
       where the body type is just `b`). The pre-PostSolve types are the solver's
       actual output and are the source of truth for what TVars the solver produced.

    3. **Type-class variables** — Elm's solver produces constrained type
       variables for numeric/comparison type classes. These never appear in
       Forall binders because they are internal solver constraints, not
       user-visible polymorphism. Recognise them by name prefix:
         - number, number1, number2, ...
         - comparable, comparable1, ...
         - appendable, appendable1, ...
         - compappend, compappend1, ...
       These are always legitimate and must be accepted globally, not per-scope.

  * For every non-negative, non-kernel expression node ID `i`:
      - Look up nodeTypesPost[i] (the final post-PostSolve type).
      - If missing, skip (TYPE_003 covers coverage).
      - Compute FreeTVars(i): the set of all Can.TVar names in nodeTypesPost[i].
      - Filter out type-class variables from FreeTVars(i).
      - Assert the remaining FreeTVars(i) ⊆ EnvTVars(i).
      - Any non-type-class TVar in FreeTVars(i) not in EnvTVars(i) is a violation.

  * Skip nodes whose TVars legitimately come from sources other than the
    enclosing Elm definition's type scheme. The skipped categories are:
      - Leaf variables (VarLocal, VarTopLevel, VarForeign, VarOperator, VarDebug):
        their types are just uses of their own or another definition's scheme.
      - VarKernel: governed by kernel-specific invariants.
      - Accessor: polymorphism is owned by the accessor's own scheme.
      - VarCtor: constructors' TVars belong to the ADT's scheme, not the local def.
      - Container literals (List, Record, Tuple): often have harmless internal
        polymorphism (e.g. [] : List a where the element type never escapes).
      - Lambda: lambda node types are checked by dedicated invariants POST_007,
        POST_008, POST_009. POST_010 does not re-verify their TVars.
      - Call nodes whose callee is a simple Var* head (VarKernel, VarTopLevel,
        VarForeign, VarOperator, VarCtor): the result type is just an
        instantiation of the callee's scheme; any TVars not in EnvTVars are
        still legitimate. Calls through a VarLocal callee (e.g. higher-order
        args, combinators) are still checked, because their result type is
        part of the current def's behavior.

    POST_010 still checks result-producing nodes: If, Case, Let, LetRec,
    LetDestruct, Binop, Negate, Access, Update, and Calls with non-trivial
    callees (VarLocal head, nested Call head, etc.).

  * For violation reporting, include:
      - The node ID
      - The expression kind (If, Case, Binop, Call, etc.)
      - The offending TVar name(s)
      - The enclosing function name
      - The full EnvTVars set (for debugging)

  * Distinguishing from related invariants:
      - POST_006 checks that PostSolve does not introduce NEW vars vs pre-PostSolve.
        POST_010 checks that ALL vars in the final type are grounded in enclosing schemes,
        catching vars that were already spurious before PostSolve.
      - POST_007/008/009 check lambda nodes specifically with structural checks.
        POST_010 skips lambdas (deferring to those invariants) and focuses on
        control-flow and result-producing nodes.
      - TYPE_007 checks pre-PostSolve bare TVars on Group A nodes. POST_010 is
        the comprehensive post-PostSolve version covering checked nodes and all TVars.

inputs: StandardTestSuites source modules, plus targeted programs with:
  * Polymorphic functions with if/case returning parameterized types (List a, Maybe a)
  * Nested let-bound polymorphic definitions with and without annotations
  * Recursive and mutually recursive let bindings
  * Closures capturing polymorphic values
  * Functions with multiple type variables where only some appear in sub-expressions
  * Unannotated functions using numeric literals and comparison operators

oracle: Every TVar in every checked node's post-PostSolve type either (a) is a
  type-class variable (number, comparable, appendable, compappend), (b) appears
  in an enclosing annotation's Forall binders, or (c) appears in the full inferred
  function type (arg pattern types + body type from pre-PostSolve nodeTypes) of an
  enclosing unannotated let-bound definition. Nodes that are legitimately polymorphic
  from other sources (constructors, container literals, kernel calls) are skipped.
  Any TVar on a checked node that satisfies none of (a)-(c) indicates an
  unconstrained node variable from constraint generation or a leaked internal
  placeholder from PostSolve.

tests: compiler/tests/TestLogic/Type/PostSolve/PostSolveNodeTypeGroundedTest.elm
--

---

## Typed Optimization Phase (TOPT_*)

--
name: TypedOptimized expressions always carry types
phase: typed optimization
invariants: TOPT_001
ir: TypedOptimized.Expr
logic: For each `TypedOptimized.Expr` variant:
  * Assert the trailing constructor argument is a `Meta { tipe, tvar }` record.
  * `typeOf` is `(metaOf expr).tipe`; test that for all expressions (after optimization) every stored `tipe` is well formed (known type names, correct arity).
inputs: TypedOptimized modules (from varied sources)
oracle: No expression constructor missing its `Meta`; `typeOf` is total and returns the stored `tipe`. The Elm type system guarantees presence; the test checks well-formedness, not correctness.
tests: compiler/tests/TestLogic/LocalOpt/TypedOptTypesTest.elm
--
--
name: Pattern matches compile to exhaustive decision trees
phase: typed optimization
invariants: TOPT_002
ir: TypedOptimized.Decider trees
logic: Compare source pattern matches to generated `Decider` trees:
  * Assert no nested patterns remain in the IR; all operate via flat bindings and destructor paths.
  * Run an independent exhaustiveness checker on the decider trees and compare with earlier pattern check results.
inputs: TypedCanonical + TypedOptimized; pattern-rich programs
oracle: Trees are structurally pattern-free, exhaustive, and behavior-equivalent to original matches.
--
--
name: Top-level annotations preserved in local graph
phase: typed optimization
invariants: TOPT_003
ir: TOpt.LocalGraphData
logic: For each top-level definition:
  * Compare its type scheme from type checking with the corresponding entry in `Annotations` inside `LocalGraphData`.
  * Assert every top-level name present in the module exists in the Annotations dict with identical scheme.
inputs: TypedOptimized modules
oracle: No missing or altered top-level schemes; later passes never need to re-run inference.
--
--
name: Typed optimization is type preserving
phase: typed optimization
invariants: TOPT_004
ir: TypedCanonical.Expr vs TypedOptimized.Expr types
logic: For transformations (inlining, DCE, case-to-decision-tree, etc.):
  * For each optimized expression, derive its expected type from the input TypedCanonical or NodeTypes.
  * Check that the stored `Can.Type` on TOpt.Expr matches that expected type via simple local rules (function arg/result, call result, etc.).
inputs: Pairs of TypedCanonical and TypedOptimized IR
oracle: Types attached to optimized expressions are always equal (alpha-equivalent) to the inferred types.
--
--
name: Function expressions encode full function type
phase: typed optimization
invariants: TOPT_005
ir: TypedOptimized function expressions
logic: For every function expression in TypedOptimized:
  * Extract its parameter `(Name, Can.Type)` list and result `Can.Type`.
  * Compute the corresponding curried TLambda chain.
  * Assert that the expression's own attached `Can.Type` equals that TLambda type.
inputs: TypedOptimized modules with varied arities and partial applications
oracle: Function types are internally consistent; arity and parameter/result types always match the TLambda-encoded type.
--
--
name: Unbox path segments carry ground single-constructor wrapper type
phase: typed optimization
invariants: TOPT_006
ir: TypedPath.Unbox segments in Decider trees within TypedOptimized.Case expressions
logic: For each TypedOptimized.Case expression in the LocalGraph, walk the Decider tree
  (Chain and FanOut nodes) and collect every TypedPath.Unbox segment from the paths.
  For each Unbox segment:
  * Verify the Unbox carries a concrete canonical wrapper type (once the data model is
    updated to include it). Currently TypedPath.Unbox is `Unbox Path` with no type;
    after the model update it should be `Unbox Can.Type Path` where the Can.Type is
    the single-constructor union type being unwrapped.
  * Assert the wrapper type corresponds to a single-constructor union (Can.Union with
    numAlts == 1 and opts == Can.Unbox).
  * Assert the single constructor has exactly one field (CtorData.numArgs == 1).
  * Assert the wrapper type is ground: walk the Can.Type and assert no free Can.TVar
    appears anywhere in the type (all type variables must have been instantiated by
    the typed optimization phase).
  * Also walk the Destructor paths in Destruct nodes for any additional Unbox segments
    and apply the same checks.
  The check should also confirm that paths WITHOUT Unbox do not contain Unbox segments
  (i.e., Unbox only appears where a single-constructor single-field type is being
  unwrapped, never for multi-constructor or multi-field types).
inputs: TypedOptimized LocalGraph from StandardTestSuites, plus targeted programs with:
  * `type Wrapper a = Wrapper a` used at concrete types (Wrapper Int, Wrapper String)
  * Nested single-constructor types (Wrapper (Wrapper Int))
  * Single-constructor types with unboxable fields (wrapper around Int, Float, Char)
  * Single-constructor types with boxed fields (wrapper around String, List, records)
  * Multi-constructor types to confirm Unbox is NOT emitted (Maybe, Result, custom enums)
  * Polymorphic wrapper types that become ground after specialization at call sites
oracle: Every TypedPath.Unbox segment carries a Can.Type that is ground, references a
  single-constructor Can.Unbox union, and that union has exactly one field. No Unbox
  segment exists for multi-constructor or multi-field types.
tests: REMOVED. compiler/tests/TestLogic/LocalOpt/UnboxPathGroundTypeTest.elm no longer exists; no replacement checker.
--

---

## Monomorphization Phase (MONO_*)

--
name: MonoType encodes fully elaborated runtime shapes
phase: monomorphization
invariants: MONO_001
ir: MonoType
logic: Inspect MonoTypes in the monomorphized IR:
  * Confirm that source-level types are represented as `MInt`, `MFloat`, `MList`, `MTuple`, `MRecord`, `MCustom`, or `MFunction`.
  * Confirm the only remaining generic vars are `MVar` with an attached `Constraint` (`CEcoValue` or `CNumber`, etc.).
inputs: Monomorphized graphs from typed modules
oracle: No other kind of partially inferred or unspecialized type representation survives at this phase.
--
--
name: No CNumber MVar at MLIR codegen entry
phase: monomorphization
invariants: MONO_002
ir: MonoType just before MLIR codegen
logic: At the boundary to MLIR generation, traverse all reachable MonoTypes and assert:
  * No `MVar` has a `CNumber` constraint.
  * Any such occurrence is reported as a compiler bug in tests.
inputs: Monomorphized graphs (including stress-randomized ones)
oracle: All numeric polymorphism is fully resolved; remaining MVars are non-numeric only.
--
--
name: CEcoValue MVars do not affect layout
phase: monomorphization
invariants: MONO_003
ir: MonoType, layout structures
logic: For every `MVar` with `CEcoValue`:
  * Check that its usage appears only in positions that do not impact layout/calling convention (e.g., ECO-only metadata).
  * Assert that record/tuple/ctor layouts and MLIR signatures are identical under any substitution of concrete source types for those vars.
inputs: Monomorphized graphs and corresponding layouts/signatures
oracle: Changing CEcoValue type arguments does not change runtime layout or calling convention; tests via differential substitution.
--
--
name: All functions are callable MonoNodes
phase: monomorphization
invariants: MONO_004
ir: MonoGraph nodes
logic: For each `MonoNode` whose `MonoType` is a function:
  * Assert the node variant is either `MonoTailFunc` or `MonoDefine` whose expression is `MonoClosure`.
  * Assert there are no function-typed nodes lacking an implementation or with incompatible constructors.
inputs: Monomorphized graphs
oracle: Every function type corresponds to an actually callable implementation; no orphan function types.
--
--
name: Specialization registry is complete and consistent
phase: monomorphization
invariants: MONO_005
ir: SpecializationRegistry + MonoGraph
logic: For each entry in `SpecializationRegistry` (keyed by `SpecKey Global MonoType`):
  * Assert `mapping` and `reverseMapping` agree in both directions: each `mapping` key's SpecId has a `Just` entry in `reverseMapping` holding that key, and each `Just` entry's key maps back to its SpecId.
  * Assert SpecIds are unique per key: no two keys share a SpecId.
  * Assert every `Just` entry has a `MonoNode`, and every `MonoNode` has a `Just` registry entry (no orphan nodes).
  * Assert each `SpecId` used in `MonoVarGlobal` refers to an existing `MonoNode`.
  * `Nothing` entries in `reverseMapping` are expected (pruned slots from MONO_022) and are not violations.
inputs: Monomorphized graphs with heavy polymorphism
oracle: 1-1 mapping between live specializations and nodes; no missing or orphan specs among live entries.
tests: compiler/tests/TestLogic/Generate/MonoGraphIntegrityTest.elm (checkers in compiler/tests/TestLogic/Generate/MonoGraphIntegrity.elm: `expectSpecRegistryComplete`, `expectMonoGraphClosed`, extended with the node-to-registry, mapping/reverseMapping agreement and per-key SpecId uniqueness checks)
--
--
name: Record and tuple layouts capture shape completely
phase: monomorphization
invariants: MONO_006
ir: RecordLayout, TupleLayout
logic: For every record/tuple type:
  * Inspect the associated layout's `fieldCount`, `indices`, and `unboxedBitmap`.
  * Reconstruct the logical field order and unboxing decisions from source types and compare.
inputs: Monomorphized graphs and layouts
oracle: Layout metadata matches the exact logical record/tuple structure; indices and unboxing flags are correct.
--
--
name: Record access matches layout metadata
phase: monomorphization
invariants: MONO_007
ir: MonoRecordAccess / MonoRecordUpdate
logic: For each record field access/update:
  * Use the record value's MonoType to find its `RecordLayout`.
  * Verify the field index and `isUnboxed` flag used in the IR matches the layout's metadata.
inputs: Monomorphized graphs
oracle: No mismatch between record access operations and layout definitions.
--
--
name: Primitive numeric types are fixed in calls
phase: monomorphization
invariants: MONO_008
ir: Function call specializations
logic: At each specialized function call:
  * Unify the canonical function type with monomorphic argument MonoTypes.
  * Assert all primitive numeric types are concretely `MInt` or `MFloat`.
  * If a mismatch is detected, classify as a monomorphization bug and treat as test failure.
inputs: Monomorphized graphs with numeric polymorphism
oracle: No unresolved or inconsistent numeric type at call sites.
--
--
name: Debug kernel calls remain polymorphic with CEcoValue
phase: monomorphization
invariants: MONO_009
ir: MonoType for Debug calls
logic: Identify polymorphic Debug kernel calls:
  * Check that monomorphization applies an empty substitution to keep type variables as `MVar`.
  * Assert those MVars always carry `CEcoValue` constraint and do not show up in layout-influencing positions.
inputs: Programs using Debug.* with polymorphic arguments
oracle: Debug calls retain polymorphic MonoTypes; only CEcoValue constraints appear.
--
--
name: MonoGraph is type complete
phase: monomorphization
invariants: MONO_010
ir: MonoGraph
logic: Traverse the entire MonoGraph:
  * Assert every referenced MonoType is present and fully elaborated (no dangling references).
  * Ensure ctorShapes for custom types include all constructors and their types.
inputs: Large monomorphized graphs
oracle: There are no missing type definitions; MonoGraph fully describes program types and constructors.
--
--
name: MonoGraph is closed and hygienic
phase: monomorphization
invariants: MONO_011
ir: MonoGraph
logic: For each local/global variable and specialization:
  * Check every `MonoVarLocal` resolves to a binder in its lexical region:
      - Parameters of the enclosing closure or tail function
      - Destruct bindings (MonoDestruct)
      - Local value definitions (MonoLet), treating any contiguous chain of
        nested MonoLets as a single mutually visible scope.
      - Forward references within such a MonoLet chain are allowed.
  * Check every `MonoVarGlobal` and `SpecId` refer to existing MonoNodes.
  * Assert no unreachable SpecIds exist (guaranteed by MONO_022 pruning pass).
inputs: Monomorphized graphs including randomized stress graphs
oracle: No dangling references, no undefined globals, no unreachable specs (impossible by construction after MONO_022).
note: Typed optimization and monomorphization encode `let rec` groups as nested
  `MonoLet` expressions. At Mono level, scoping for such chains is *mutual*, not
  sequential: all definitions in a contiguous `MonoLet` chain are considered in
  scope for each other's bodies and for the chain's final body. MONO_011 enforces
  that every `MonoVarLocal` is backed by some binder in this sense, rather than
  enforcing source-level sequential-let rules.
--
--
name: Function arity matches parameters and closure info
phase: monomorphization
invariants: MONO_012
ir: MonoNodes with function types
logic: For each function/closure node:
  * Compare the function MonoType's arity with the parameter list length and closure bindings.
  * Verify each call site's argument count matches the function's MonoType (allowing partial application where supported).
inputs: Monomorphized graphs with varied arities and partial applications
oracle: All call sites are well-formed w.r.t. MonoType; no over/under-application.
--
--
name: Constructor layouts define consistent custom types
phase: monomorphization
invariants: MONO_013
ir: CtorLayout and custom nodes
logic: For each custom type and each constructor:
  * Verify `CtorLayout` field count and ordering match the constructor definition.
  * Assert `unboxedBitmap` matches which fields are unboxed primitives.
  * Check all construction and pattern matching nodes adhere to the same layout.
inputs: Monomorphized graphs with many custom types
oracle: No discrepancy between constructor use sites and their layouts.
--
--
name: Structurally equivalent layouts are canonical
phase: monomorphization
invariants: MONO_014
ir: RecordLayout / TupleLayout
logic: Search for record/tuple types that are structurally equivalent (same fields and unboxing decisions):
  * Check they either share the same layout identifier or produce layouts whose `indices` and `unboxedBitmap` are identical.
inputs: Monomorphized graphs with many similar record/tuple types
oracle: No spurious duplication of equivalent layouts; layout metadata is canonicalized.
--
--
name: Accessor extension variables are unified with full record type
phase: monomorphization
invariants: MONO_015
ir: Accessor function specializations
logic: When an accessor like `.name` with canonical type `{ ext | name : T } -> T` is passed as a first-class function:
  * Assert the extension variable `ext` is unified with the full record type from the call site.
  * Verify specialization receives the complete record layout, not just explicitly named fields.
inputs: Programs passing accessors as first-class functions
oracle: Accessor specializations have complete record layouts; no partial layouts.
--
--
--
name: Registry type matches node type
phase: monomorphization
invariants: MONO_017
ir: MonoGraph (nodes + registry)
logic: For each entry in registry.reverseMapping:
  * Skip `Nothing` entries (pruned slots from MONO_022, not violations)
  * For `Just (global, regMonoType, maybeLambda)`:
    * Look up node at graph.nodes[specId]
    * If node not found: violation (orphan registry entry)
    * Otherwise: assert regMonoType == nodeType(node)
  * nodeType extracts the MonoType from any MonoNode variant
inputs: Monomorphized graphs
oracle: Every live registry entry's MonoType matches the corresponding node's type.
tests: compiler/tests/TestLogic/Monomorphize/RegistryNodeTypeConsistencyTest.elm
--
--
name: MonoCase branches match case result type
phase: monomorphization
invariants: MONO_018
ir: MonoCase expressions
logic: For every MonoCase _ _ decider jumps resultType:
  * For each (idx, branchExpr) in jumps:
      Assert Mono.typeOf branchExpr == resultType
  * Walk the decider tree:
      For each Leaf (Inline expr): Assert Mono.typeOf expr == resultType
      For each Leaf (Jump idx): No check needed (checked via jumps)
  * Recursively check all sub-expressions in the MonoGraph
inputs: Monomorphized graphs
oracle: MonoCase resultType agrees with the types of all branch expressions.
tests: compiler/tests/TestLogic/Monomorphize/MonoCaseBranchResultTypeTest.elm
--
--
name: Lambda IDs are unique within graph
phase: monomorphization
invariants: MONO_019
ir: MonoGraph (all MonoClosure and MonoTailFunc nodes)
logic: Collect all lambdaId values from:
  * closureInfo.lambdaId in MonoClosure expressions
  * Any lambdaId in related structures
Assert the collected set has no duplicates.
inputs: Monomorphized graphs with many closures
  `ClosureInfo.srcLambda` is exempt: instances sharing a source-lambda id is intended LSS semantics.
  Run the check on the graph after monomorphization, after GlobalOpt, and after CAF hoisting.
  Backstop in production: `Generate.MLIR.Lambdas` crashes when two different lambdas are queued under one name instead of silently dropping one.
inputs: Monomorphized graphs with many closures (the standard test catalogue) plus two hand-built graphs (distinct ids, accepted; one id in two specs, reported)
oracle: Every closure/function has a unique lambdaId.
tests: compiler/tests/TestLogic/GlobalOpt/LambdaIdUniquenessTest.elm (checker compiler/tests/TestLogic/GlobalOpt/LambdaIdUniqueness.elm)
--
--
name: No CEcoValue MVar in user-defined function types
phase: monomorphization
invariants: MONO_021
ir: MonoGraph (all reachable MonoDefine, MonoTailFunc, MonoClosure, MonoTailDef nodes per MONO_022)
logic: Walk every reachable MonoNode in the MonoGraph and every sub-expression recursively:
  * Only inspect nodes whose specId is reachable from main via callEdges (per MONO_022)
  * For MonoDefine: check the node MonoType for CEcoValue MVar in function positions
  * For MonoTailFunc: check the node MonoType AND each parameter's MonoType
  * For MonoClosure (in expressions): check closureInfo.params types and the closure's expression MonoType
  * For MonoTailDef (local tail-rec defs in let bindings): check each parameter's MonoType
  * Recursively descend into all sub-expressions (let bodies, case branches, if branches, call args, etc.)
  * MonoExtern and MonoManagerLeaf nodes are explicitly exempted (kernel ABI types may retain CEcoValue)
  * collectCEcoValueVars recursively walks a MonoType and collects all MVar names with CEcoValue constraint
  * Any CEcoValue MVar found in a reachable user-defined function parameter or result type is a violation
inputs: Monomorphized graphs, especially programs with local tail-recursive functions (MonoTailDef),
  nested closures, and polymorphic local definitions that should be fully specialized at call sites.
  Includes targeted cases mirroring LocalTailRecSimpleTest and TailRecWithLocalTailDefTest E2E tests.
oracle: No reachable user-defined function or closure MonoType contains MVar with CEcoValue constraint;
  CEcoValue is restricted to kernel ABI types only. Unreachable template specializations are removed by MONO_022.
tests: compiler/tests/TestLogic/Monomorphize/NoCEcoValueInUserFunctionsTest.elm
--
--
name: All specializations are reachable from main
phase: monomorphization
invariants: MONO_022
ir: MonoGraph (nodes, callEdges, registry, ctorShapes)
logic: Recompute reachability from mainSpecId over callEdges (BFS/DFS):
  * Assert every key in nodes is in the reachable set
  * Assert every Just entry in reverseMapping has a specId in the reachable set
  * Assert every value in registry.mapping is in the reachable set
  * Assert every key in ctorShapes corresponds to a type referenced by a reachable node
  * If main is Nothing (library mode), all entries are considered reachable
inputs: Monomorphized graphs after pruning
oracle: No unreachable specializations exist in the pruned graph. All registry, node, and
  ctorShape entries correspond to specializations reachable from the main entry point.
--
--
name: Fully monomorphic specializations have no CEcoValue in reachable MonoTypes
phase: monomorphization
invariants: MONO_024
ir: MonoGraph (registry.reverseMapping, nodes, all sub-expressions)
logic: For each SpecId in the MonoGraph:
  * Look up the specialization key MonoType from registry.reverseMapping[specId].
  * Skip pruned entries (Nothing in reverseMapping).
  * Skip entries whose key MonoType is NOT fully monomorphic: if the key MonoType
    contains any MVar with CNumber or CEcoValue constraint, or contains MErased,
    skip this entry (the invariant only applies to fully monomorphic keys).
  * For the remaining (fully monomorphic) specialization entries:
      - Look up the implementing MonoNode at graph.nodes[specId].
      - Recursively traverse ALL MonoTypes reachable from the node:
          * The node's own MonoType (via nodeType)
          * For MonoTailFunc: each parameter's MonoType
          * For MonoDefine containing MonoClosure: closureInfo.params types,
            closureInfo.captures types (if exposed), and the closure body expression
          * Recursively descend into all sub-expressions:
              - MonoLet: the bound expression type and body type
              - MonoCase: the result type AND all branch expression types
                (both jump targets and inline Leaf expressions in the decider)
              - MonoCall: the result type and all argument expression types
              - MonoIf: both branch types
              - MonoClosure (nested): params, captures, body
              - MonoTailDef: parameter types
              - MonoDestruct: destructor types
              - All other expression variants: via Mono.typeOf
      - For each MonoType encountered, check for MVar with CEcoValue constraint
        using collectCEcoValueVars (or Mono.containsCEcoMVar).
      - Any CEcoValue MVar found is a violation: it indicates that the
        monomorphization substitution failed to propagate the concrete type
        from the specialization key into the implementing node's types.
  * Distinguish from MONO_021: MONO_021 checks ALL reachable user-defined
    functions for CEcoValue in function parameter/result positions. MONO_024
    is stricter for fully monomorphic specialization keys but broader in
    scope (checks ALL MonoType positions, not just function positions).
inputs: Monomorphized graphs from StandardTestSuites, plus targeted programs with:
  * Polymorphic functions called at multiple concrete types (e.g., identity
    function called with Int and String at different sites)
  * Higher-order functions where type variables flow into local definitions
  * Nested closures where outer type variables must propagate to inner lambdas
  * Let-bound polymorphic values used at concrete types
oracle: For every specialization with a fully monomorphic key, the entire
  expression tree contains no CEcoValue MVar. Any surviving CEcoValue in
  this context is a specialization bug, not a valid polymorphic residual.
tests: compiler/tests/TestLogic/Monomorphize/FullyMonomorphicNoCEcoValueTest.elm
--
--
name: Closure MonoType matches specialization key
phase: monomorphization
invariants: MONO_025
ir: MonoGraph (registry.reverseMapping, nodes with MonoClosure/MonoTailFunc)
logic: For each SpecId in the MonoGraph:
  * Look up the specialization key (Global, keyMonoType, maybeLambdaId) from
    registry.reverseMapping[specId]. Skip Nothing entries.
  * Look up the implementing MonoNode at graph.nodes[specId].
  * Only check nodes that are user-defined functions/closures:
      - MonoDefine whose expression is MonoClosure
      - MonoTailFunc
      - Skip MonoCtor, MonoEnum, MonoExtern, MonoManagerLeaf (not closures)
  * Extract the closure's actual parameter types and result type:
      - For MonoTailFunc params body monoType:
          paramTypes = List.map Tuple.second params
          resultType = Mono.typeOf body (or extract from monoType)
      - For MonoDefine (MonoClosure closureInfo body closureMonoType):
          paramTypes = List.map Tuple.second closureInfo.params
          resultType = Mono.typeOf body (or extract from closureMonoType)
  * Extract expected parameter and result types from the specialization key:
      - Flatten the key MonoType: recursively peel MFunction layers to get
        all parameter types and the final non-MFunction result type.
      - The flattened parameter list may be longer than the closure's params
        (for functions that return functions / nested lambdas). Only compare
        the prefix matching the closure's parameter count.
  * Assert consistency:
      - For each i in range(0, length(closureParamTypes)):
          closureParamTypes[i] == flattenedKeyParamTypes[i]
      - If the closure is fully saturated (closureParamCount == flattenedKeyParamCount):
          closureResultType == flattenedKeyResultType
      - If the closure returns a function (closureParamCount < flattenedKeyParamCount):
          closureResultType is MFunction whose flattening equals the remaining
          key param types and key result type
  * Comparison should use structural MonoType equality (not alpha-equivalence,
    since MonoTypes are fully concrete after monomorphization for non-kernel
    specializations). For specialization keys containing MVar/MErased, use
    a relaxed comparison that treats MVar(CEcoValue) and MErased as equivalent.
inputs: Monomorphized graphs from StandardTestSuites, plus targeted programs with:
  * Simple monomorphic functions (identity at Int, at String)
  * Multi-arity functions with currying (functions returning functions)
  * Functions with record parameters (to test field ordering in MonoType)
  * Polymorphic functions specialized at multiple types
  * Local closures capturing outer variables
  * Tail-recursive functions (MonoTailFunc nodes)
oracle: Every closure/function node's parameter types and result type
  are consistent with what its specialization key MonoType implies.
  Any mismatch indicates the monomorphization produced a closure whose
  types diverge from its registry entry, which would cause ABI mismatches
  at call sites.
tests: compiler/tests/TestLogic/Monomorphize/ClosureSpecKeyConsistencyTest.elm
--
--
name: Unbox paths resolve to unique wrapper MonoType with matching CtorLayout
phase: monomorphization
invariants: MONO_026
ir: MonoPath.MonoUnbox segments in MonoGraph decision trees and destructors
logic: For each reachable MonoNode in the MonoGraph, walk all MonoExpr trees and collect
  every MonoPath that contains a MonoUnbox segment. For each MonoUnbox resultType subPath:
  * Extract the container (wrapper) MonoType via Mono.getMonoPathType subPath.
  * Assert the container type is an MCustom (not MInt, MList, MVar, etc.).
  * Look up the container MonoType in monoGraph.ctorShapes using
    Mono.toComparableMonoType as the key.
  * Assert the lookup succeeds (the wrapper type has an entry in ctorShapes).
  * Assert the ctorShapes entry has exactly one CtorShape (single-constructor type).
  * Assert that single CtorShape has exactly one fieldType (single-field constructor).
  * Compute CtorLayout from the CtorShape via Types.computeCtorLayout.
  * Assert the CtorLayout has exactly one FieldInfo entry.
  * Assert the MonoUnbox resultType equals the CtorShape's single fieldType
    (the monomorphization computed the correct unwrapped field type).
  * If the field is unboxable (Int, Float, Char), assert FieldInfo.isUnboxed == True
    and CtorLayout.unboxedBitmap == 1.
  * If the field is NOT unboxable, assert FieldInfo.isUnboxed == False
    and CtorLayout.unboxedBitmap == 0.
  The check also verifies the negative case: no MonoIndex or MonoField segment
  references a single-constructor single-field type that should have been MonoUnbox.
inputs: Monomorphized graphs from StandardTestSuites, plus targeted programs with:
  * `type Wrapper a = Wrapper a` instantiated at Int (unboxable field → bitmap 1)
  * `type Wrapper a = Wrapper a` instantiated at String (boxed field → bitmap 0)
  * `type Id = Id Int` (concrete single-constructor, single-field, unboxable)
  * `type Name = Name String` (concrete single-constructor, single-field, boxed)
  * Nested wrappers: `type Inner = Inner Int`, `type Outer = Outer Inner`
  * Polymorphic wrappers specialized at multiple concrete types in the same program
  * Multi-constructor types to confirm MonoUnbox is NOT used (Maybe, Result)
  * Single-constructor multi-field types to confirm MonoUnbox is NOT used
oracle: Every MonoUnbox segment's container type exists in ctorShapes with exactly one
  single-field constructor. The MonoUnbox resultType matches the CtorShape fieldType.
  The CtorLayout unboxed bitmap correctly reflects whether the single field is an
  unboxable primitive. No MonoUnbox is present for multi-constructor or multi-field
  types.
tests: REMOVED. compiler/tests/TestLogic/Monomorphize/UnboxCtorLayoutConsistencyTest.elm no longer exists; no replacement checker.
--
--
name: MonoVarGlobal type arity matches referenced node arity
phase: monomorphization (checked after GlobalOpt)
invariants: MONO_027
ir: MonoVarGlobal references in MonoGraph after GlobalOpt
logic: For each reachable MonoNode in the optimized MonoGraph, walk all MonoExpr trees and
  collect every MonoVarGlobal(region, specId, monoType). For each such reference:
  * Look up graph.nodes[specId] to get the actual MonoNode.
  * Skip if the node is Nothing (pruned) or a non-function node (MonoCtor, MonoEnum,
    MonoExtern, MonoManagerLeaf) — these do not have closure-level arity.
  * Compute the flattened function arity of the MonoVarGlobal's carried monoType
    (recursively peel MFunction layers and count all parameter slots).
  * Compute the flattened function arity of the node's monoType (via Mono.nodeType).
  * Assert the two arities are equal.
  * A mismatch indicates that buildCurriedFuncType (or similar) produced a truncated
    function type for a partial application, losing unsupplied parameter stages.
  The check runs after GlobalOpt because staging canonicalization (GOPT_001) may adjust
  node arities by flattening closure parameter lists. After GlobalOpt, the node arity is
  the definitive source of truth.
inputs: Monomorphized + GlobalOpt graphs from StandardTestSuites, plus targeted programs with:
  * SKI-style combinators built from partial application: b = s (k s) k, c = s (b b s) (k k)
  * Functions where partial application returns a function: getOp op = case op of ...
  * Partial application of multi-param functions in let bindings: let mapF = map f in ...
  * Higher-order functions applied with fewer args than total params
oracle: Every MonoVarGlobal's carried type has the same flattened arity as the node it
  references. Any arity mismatch is a monomorphization type-truncation bug.
tests: compiler/tests/TestLogic/Monomorphize/MonoVarGlobalArityConsistencyTest.elm
--
--
name: Number residuals survive until Prune closes them to Int
phase: monomorphization
invariants: MONO_028
ir: MonoGraph after monomorphization (both engines)
logic: Under each mono engine (the default solver engine and the subst engine):
  * Neither engine defaults `MVar _ CNumber` to `MInt` during the specialization fixpoint (solver: `MonoSolver.Zonk` stamps residuals from `superVars`; subst: `TypeSubst`).
  * `Prune.pruneUnreachableSpecs` closes every residual to `MInt` while copying live nodes, and closes `registry.reverseMapping`.
  * After the pipeline, walk the signatures of every fully monomorphic spec and assert no `MVar _ CNumber` remains.
inputs: Standard test catalogue, compiled once per engine
oracle: No number type variable survives into a fully monomorphic spec signature; codegen's MONO_002 crash never fires.
tests: compiler/tests/TestLogic/Monomorphize/FullyMonomorphicNoCEcoValueTest.elm (checker FullyMonomorphicNoCEcoValue.elm, run under both engines)
--

---

## Global Optimization Phase (GOPT_*)

--
name: Closure params match stage arity
phase: global optimization
invariants: GOPT_001
ir: MonoClosure after GlobalOpt
logic: For every MonoClosure with MFunction type after GlobalOpt:
  * Compute stageArity = length of outermost MFunction param list
  * Assert length(closureInfo.params) == stageArity
  * Established by Staging.regroupNode in GlobalOpt; checked at compile time under mono.validate by Compiler.Pipeline.Steps.checkClosureStaging
inputs: GlobalOpt output graphs
oracle: All closures have param counts matching their stage arity.
tests: compiler/tests/TestLogic/Generate/MonoFunctionArityTest.elm (replaces the removed TestLogic/GlobalOpt/ClosureStageArityTest.elm)
--
--
name: Case/if joins claim no staging beyond what all branches agree on
phase: global optimization
invariants: GOPT_003
ir: MonoCall CallInfo whose callee value can come from a MonoCase/MonoIf join, after GlobalOpt (production pipeline)
logic: For every MonoCall with CallDirectKnownSegmentation whose callee is a global or closure:
  * Walk the callee body the same way MonoGlobalOptimize.closureBodyStageArities does (case jump targets and decider Inline leaves through Chain/FanOut; if branches and the else)
  * If the reached join's branches have different stage arities, assert the call claims nothing past the first stage (no initialRemaining/remainingStageArities derived from it)
  * Branches keep their own staging; they are never re-staged to agree (rewritten 2026-10-06; the former wrapper-based normalizer was unreachable)
  * MONO_018's pre-GlobalOpt type check is separate and unchanged
inputs: SourceIR JoinpointABICases (incl. category 6: joins η-expansion cannot dissolve: let-bound, in a list, as an argument, in a record field), compiled through runToGlobalOpt (production pipeline)
oracle: No call derives a staging from a join whose branches disagree; such calls are CallSegmentationUnknown/CallGenericApply and the runtime applies them by the closure header.
tests: compiler/tests/TestLogic/Monomorphize/MonoCaseBranchResultType.elm (expectHonestJoinStaging); E2E test/eco-mlir/src/Gopt003CaseStagingTest.elm
--
--
name: No placeholder CallInfo after GlobalOpt
phase: global optimization
invariants: GOPT_010
ir: MonoCall expressions
logic: Walk all MonoCall expressions in the optimized graph:
  * Assert callInfo does not equal defaultCallInfo
  * defaultCallInfo has stageArities=[] and initialRemaining=0
  * Every call site must have a computed CallInfo reflecting staging decisions
inputs: GlobalOpt output graphs
oracle: Every MonoCall has computed CallInfo; no placeholders remain.
tests: compiler/tests/TestLogic/GlobalOpt/CallInfoCompleteTest.elm
--
--
name: StageCurried stageArities is non-empty and positive
phase: global optimization
invariants: GOPT_011
ir: CallInfo in MonoCall
logic: For every MonoCall with callModel == StageCurried:
  * Assert stageArities is non-empty
  * Assert all elements in stageArities are positive integers
inputs: GlobalOpt output graphs
oracle: StageCurried calls always have valid stage arities.
tests: compiler/tests/TestLogic/GlobalOpt/CallInfoCompleteTest.elm
--
--
name: stageArities sum equals flattened arity
phase: global optimization
invariants: GOPT_012
ir: CallInfo in MonoCall
logic: For every MonoCall with StageCurried callModel:
  * Compute sum = List.sum callInfo.stageArities
  * Compute flattenedArity = total params in flattened MFunction type
  * Assert sum == flattenedArity
inputs: GlobalOpt output graphs with various function arities
oracle: Stage groupings cover exactly all function parameters.
tests: compiler/tests/TestLogic/GlobalOpt/CallInfoCompleteTest.elm
--
--
name: PAP remaining-arity semantics
phase: global optimization
invariants: GOPT_013
ir: CallInfo in MonoCall for partial applications
logic: For StageCurried calls creating/extending PAPs:
  * Assert callInfo.initialRemaining == List.sum callInfo.remainingStageArities
  * remainingStageArities contains arities of unsatisfied stages
  * Example: stageArities=[2,3], argCount=2 -> remainingStageArities=[3], initialRemaining=3
inputs: GlobalOpt graphs with partial applications
oracle: initialRemaining correctly reflects unsatisfied stages.
tests: compiler/tests/TestLogic/GlobalOpt/CallInfoCompleteTest.elm
--
--
name: isSingleStageSaturated semantics
phase: global optimization
invariants: GOPT_014
ir: CallInfo in MonoCall
logic: Assert callInfo.isSingleStageSaturated is true iff:
  * This call does not create/extend a PAP for the current stage
  * Equivalently: argCount >= stageArities[0]
inputs: GlobalOpt graphs with various call patterns
oracle: Flag correctly identifies single-stage saturation.
tests: compiler/tests/TestLogic/GlobalOpt/CallInfoCompleteTest.elm
--
--
name: FlattenedExternal has no staged currying
phase: global optimization
invariants: GOPT_015
ir: CallInfo in MonoCall for kernel/extern calls
logic: For every MonoCall with callModel == FlattenedExternal:
  * Assert stageArities == []
  * Assert remainingStageArities == []
  * Assert initialRemaining == 0
  * MLIR treats such calls as flat ABI calls
inputs: GlobalOpt graphs with kernel calls
oracle: Kernel calls have empty stage information.
tests: compiler/tests/TestLogic/GlobalOpt/CallInfoCompleteTest.elm
--
---

## MLIR Codegen Phase (CGEN_*)

--
name: Boxing only between primitives and eco.value
phase: MLIR codegen
invariants: CGEN_001
ir: Generated MLIR for boxing/unboxing
logic: Inspect MLIR for boxing/unboxing operations:
  * Assert they only convert between primitive MLIR types (i64, f64, i32) and `!eco.value`.
  * Any conversion between mismatched primitives (e.g., i64 <-> f64) is reported as a monomorphization bug for test purposes.
inputs: MLIR from a variety of programs, especially numeric ones
oracle: All boxing/unboxing edges are primitive <-> eco.value; no primitive <-> different-primitive patches.
--
--
name: Partial applications routed through closure generation
phase: MLIR codegen
invariants: CGEN_002
ir: Generated calls in MLIR
logic: For each call where the result MonoType is still a function:
  * Assert `generateCall` routes it to closure generation and emits `eco.papExtend` instead of a direct call.
  * Verify the resulting MLIR function type matches the expected partially applied type.
inputs: Programs with many partial applications
oracle: No direct calls producing function-typed results; all partials go through closure machinery.
--
--
name: Closure ops compute unboxed bitmaps from SSA types
phase: MLIR codegen
invariants: CGEN_003
ir: eco.papCreate, eco.papExtend ops
logic: For closure partial application and application ops:
  * Compute unboxed bitmaps solely from SSA operand MLIR types after closure-boundary normalization.
  * Only unboxable primitives (i64, f64, i32) are marked unboxed.
  * Bool (i1) and all other operands must be treated as !eco.value.
  * Assert `_operand_types`, `unboxed_bitmap`, and `newargs_unboxed_bitmap` exactly match SSA operand types and layout.
inputs: Monomorphized programs using closures
  * In the C++ dialect, PapExtendOp::verifySymbolUses checks a typed papExtend's newarg types against the evaluator params: the papCreate the closure traces to (through partial typed extends and block arguments whose incoming values share one creation), and the _fast_evaluator clone of a saturated stamped site (SD-7).
oracle: Bitmaps match SSA types; no i1 in closure captures; attributes consistent with runtime expectations.
tests: compiler/tests/TestLogic/Generate/CodeGen/UnboxedBitmapTest.elm, test/codegen/sd7_pap_extend_newarg_via_block_arg.mlir, test/codegen/sd7_pap_extend_newarg_via_param_fast_evaluator.mlir (C++ verifier)
--
--
name: Destruct paths follow destructor MonoType
phase: MLIR codegen
invariants: CGEN_004
ir: MLIR destruct and eco.project usage
logic: For each destruct operation:
  * Confirm `generateDestruct` and `generateMonoPath` use the destructor's MonoType to determine the path target MLIR type.
  * Assert they do not use the body result type in that computation.
inputs: Programs with complex destructuring
oracle: Destruct results have their natural type; no unintended unboxing or type mismatch.
tests: NOT YET IMPLEMENTED
--
--
name: Heap projection respects layout bitmap
phase: MLIR codegen
invariants: CGEN_005
ir: generateMonoPath and eco.project ops
logic: For generateMonoPath projecting heap fields into SSA operands:
  * If the heap layout bitmap marks the field unboxed -> result is immediate SSA operand.
  * Otherwise -> result is !eco.value.
inputs: MLIR with record/tuple/custom field projections
oracle: eco.project results match heap layout bitmap; no incorrect unboxing.
tests: DOCUMENTED BUT NOT ENFORCED — the test was removed because it cannot correlate projections to their corresponding constructions without SSA use-def chain tracking, causing false positives when multiple record types coexist in a module.
--
--
name: Let bindings preserve representation
phase: MLIR codegen
invariants: CGEN_006
ir: MLIR let bindings / SSA values
logic: Inspect MLIR generated for `generateLet`:
  * Check that SSA values bound to let names have the same MLIR type as the defining expression.
  * Confirm no spurious `eco.construct` wrapping is introduced solely by let binding.
inputs: MLIR from programs with nested lets and various boxed/unboxed values
oracle: Let-bindings are representation-transparent; type and representation are identical pre/post binding.
--
--
name: Argument boxing only adjusts eco.value vs unboxed
phase: MLIR codegen
invariants: CGEN_007
ir: MLIR calls and boxing helpers
logic: For calls where `boxToMatchSignatureTyped` is invoked:
  * Compare actual SSA operand types with the callee signature's ABI types (`Types.monoTypeToAbi` of the expected MonoTypes).
  * Ensure the only adjustments are between boxed (`!eco.value`) and corresponding unboxed primitives.
  * No primitive kind changes (i64 <-> f64) are introduced.
inputs: MLIR with mixed boxed/unboxed call arguments
oracle: Adjustments are limited to boxing; primitive kinds stay identical.
--
--
name: _operand_types exactly match SSA operand types
phase: MLIR codegen
invariants: CGEN_008
ir: eco.construct / eco.project / eco.call / eco.return ops
logic: For each of these ops:
  * Capture the SSA operand types.
  * Compare with `_operand_types` attribute list.
  * Assert exact one-to-one type equality and order.
inputs: Generated MLIR modules
oracle: No divergence between operand types and recorded attributes.
tests: compiler/tests/TestLogic/Generate/CodeGen/OperandTypesAttrTest.elm
--
--
name: Bool is i1 in SSA and boxed only at boundaries
phase: MLIR codegen
invariants: CGEN_009
ir: MLIR boolean values
logic: Booleans:
  * Every Bool SSA value inside a function body is i1 (literals are `arith.constant` i1).
  * A True/False `eco.constant` yields `!eco.value`.
  * No i1 operand reaches `eco.construct.*`, `papCreate`, `papCreateGroup`, `papExtend`, `eco.call` or `eco.return`: Bool is boxed to the embedded True/False constants at ABI, heap, closure and call boundaries.
inputs: MLIR with boolean operations and constants
oracle: i1 inside bodies; !eco.value at every boxed boundary.
tests: compiler/tests/TestLogic/Generate/CodeGen/BooleanConstantsTest.elm
--
--
name: eco.case is SSA value-producing with eco.yield
phase: MLIR codegen
invariants: CGEN_010
ir: eco.case ops
logic: For each `eco.case`:
  * Verify it has explicit MLIR result types on the op itself (not via result_types/caseResultTypes attribute).
  * Verify every alternative region terminates with `eco.yield`.
  * Verify each `eco.yield` operand arity and types exactly match the eco.case result types.
inputs: MLIR for pattern matches and cases
oracle: All eco.case ops produce SSA values; all alternatives end with eco.yield matching result types.
tests: compiler/tests/TestLogic/Generate/CodeGen/CaseTerminationTest.elm
--
--
name: All eco.call targets exist as func.func
phase: MLIR codegen
invariants: CGEN_011
ir: MLIR functions and eco.call ops
logic: Use the UndefinedFunction pass or equivalent:
  * Collect all `eco.call` targets.
  * Ensure for each target there is a `func.func` definition or declaration with matching signature.
  * In the C++ dialect, CallOp::verifySymbolUses compares each direct eco.call's operand and result types with the callee func.func signature (SD-6).
inputs: Generated MLIR modules
oracle: No undefined function symbols; mismatches are caught and fail tests.
tests: test/codegen/sd6_direct_call_arg_type_mismatch.mlir, test/codegen/sd6_direct_call_arg_count_mismatch.mlir (C++ verifier)
--
--
name: CEcoValue MVars always lower to eco.value
phase: MLIR codegen
invariants: CGEN_013
ir: MonoType containing MVar(CEcoValue) -> MLIR types
logic: Identify all MonoType components that are `MVar` with `CEcoValue`:
  * Confirm that their MLIR type is always `!eco.value` in every use.
inputs: MLIR modules derived from CEcoValue-heavy code
oracle: No influence of CEcoValue type vars on MLIR primitive types or layouts; always eco.value.
--
--
name: MLIR computes ctor layouts only from MonoGraph ctorShapes
phase: MLIR codegen
invariants: CGEN_014
ir: MLIR for constructors / pattern matches + MonoGraph.ctorShapes
logic: For union constructors and matches:
  * Verify each `eco.construct.custom`'s `tag`, `size` and `slot_kinds` equal `Types.computeCtorLayout` of the graph's `ctorShapes` entry.
  * The no-GlobalTypeEnv half is structural: `Compiler/Generate/MLIR/` has no reference to `GlobalTypeEnv`, so it is not tested.
inputs: MLIR and MonoGraph snapshots
oracle: All constructor metadata is computed from the MonoGraph's ctorShapes; no GlobalTypeEnv reads during MLIR codegen.
tests: compiler/tests/TestLogic/Generate/CodeGen/CtorLayoutConsistencyTest.elm
--
--
name: MChar maps to i32
phase: MLIR codegen
invariants: CGEN_015
ir: Char values in MLIR
logic: Assert the type mapping (`Types.monoTypeToAbi`) maps MChar to i32 (Eco_Char), a Unicode code point:
  * All codegen char constants and ops must use i32; an astral literal such as '😀' is the single constant 128512.
inputs: MLIR with char operations
oracle: No other width for char values; all use i32.
tests: compiler/tests/TestLogic/Generate/CodeGen/CharTypeMappingTest.elm
--
--
name: List construction uses eco.construct.list
phase: MLIR codegen
invariants: CGEN_016
ir: List construction ops
logic: List values are constructed:
  * With eco.construct.list for Cons cells.
  * With eco.constant Nil for empty lists.
  * Never with eco.construct.custom.
inputs: MLIR with list operations
oracle: No eco.construct.custom for lists.
tests: compiler/tests/TestLogic/Generate/CodeGen/ListConstructionTest.elm
--
--
name: Tuple construction uses dedicated ops
phase: MLIR codegen
invariants: CGEN_017
ir: Tuple construction ops
logic: Tuples are constructed:
  * With eco.construct.tuple2 for 2-tuples.
  * With eco.construct.tuple3 for 3-tuples.
  * Never with eco.construct.custom.
inputs: MLIR with tuple operations
oracle: No eco.construct.custom for tuples.
tests: compiler/tests/TestLogic/Generate/CodeGen/TupleConstructionTest.elm
--
--
name: Record construction uses eco.construct.record or eco.constant
phase: MLIR codegen
invariants: CGEN_018
ir: Record construction ops
logic: Records are constructed:
  * With eco.construct.record when field_count is nonzero.
  * With eco.constant EmptyRec for empty records (never heap allocated).
inputs: MLIR with record operations
oracle: Empty records are constants; non-empty use eco.construct.record.
tests: compiler/tests/TestLogic/Generate/CodeGen/RecordConstructionTest.elm
--
--
name: Well-known singletons use eco.constant
phase: MLIR codegen
invariants: CGEN_019
ir: Unit, True, False, Nil, Nothing, EmptyString, EmptyRec
logic: These values are always created via eco.constant:
  * Never via eco.construct or allocation.
inputs: MLIR with singleton values
oracle: All singletons are eco.constant.
tests: compiler/tests/TestLogic/Generate/CodeGen/SingletonConstantsTest.elm
--
--
name: eco.construct.custom matches CtorLayout
phase: MLIR codegen
invariants: CGEN_020
ir: eco.construct.custom ops
logic: eco.construct.custom is used only for user-defined custom ADTs:
  * Its tag, size, and slot_kinds attributes match the CtorLayout that codegen computes (`Types.computeCtorLayout`) from the MonoGraph's ctorShapes.
  * Operand count matches layout.
inputs: MLIR with custom type construction
oracle: Attributes match layout; no mismatched construction.
tests: compiler/tests/TestLogic/Generate/CodeGen/CustomConstructionTest.elm
--
--
name: List destructuring uses dedicated projection ops
phase: MLIR codegen
invariants: CGEN_021
ir: List projection ops
logic: List destructuring uses:
  * eco.project.list_head and eco.project.list_tail only.
  * Never eco.project.custom or tuple or record projection ops.
inputs: MLIR with list destructuring
oracle: Only list-specific projection ops for lists.
tests: compiler/tests/TestLogic/Generate/CodeGen/ListProjectionTest.elm
--
--
name: Tuple destructuring uses dedicated projection ops
phase: MLIR codegen
invariants: CGEN_022
ir: Tuple projection ops
logic: Tuple destructuring uses:
  * eco.project.tuple2 or eco.project.tuple3 with field index in range.
  * Never eco.project.custom or eco.project.record.
inputs: MLIR with tuple destructuring
oracle: Only tuple-specific projection ops for tuples.
tests: compiler/tests/TestLogic/Generate/CodeGen/TupleProjectionTest.elm
--
--
name: Record field access uses eco.project.record
phase: MLIR codegen
invariants: CGEN_023
ir: Record projection ops
logic: Record field access uses:
  * eco.project.record with field_index in range.
  * Never eco.project.custom.
inputs: MLIR with record field access
oracle: Only record projection ops for records.
tests: compiler/tests/TestLogic/Generate/CodeGen/RecordProjectionTest.elm
--
--
name: Custom ADT field access uses eco.project.custom
phase: MLIR codegen
invariants: CGEN_024
ir: Custom projection ops
logic: Custom ADT field access uses:
  * eco.project.custom with field_index in range.
  * No other projection op is used for custom ADT fields.
inputs: MLIR with custom type destructuring
oracle: Only eco.project.custom for custom types.
tests: compiler/tests/TestLogic/Generate/CodeGen/CustomProjectionTest.elm
--
--
name: All construct ops produce !eco.value; make ops produce aggregates
phase: MLIR codegen
invariants: CGEN_025
ir: eco.construct.* and eco.make.* ops
logic: All eco.construct.* operations produce !eco.value results:
  * Regardless of whether any fields are stored unboxed.
  The SSA-only eco.make.* family produces aggregate types (!eco.tuple2 etc.):
  * The front end emits eco.make.tuple2, eco.make.tuple3 and eco.make.custom under aggPromote (default on).
  * eco.make.record, eco.make.cons and eco.make.closure_env have no producer; only hand-written fixtures use them.
inputs: MLIR with construction ops; lit fixtures for the make.* family
oracle: construct.* result type is always !eco.value; make.* results are aggregate types and lower without heap allocation.
tests: compiler/tests/TestLogic/Generate/CodeGen/ConstructResultTypeTest.elm (construct.* half), test/codegen/value_tuple2.mlir, value_tuple3.mlir, value_custom.mlir, value_record3.mlir, value_cons.mlir, value_closure_env.mlir, test/eco-elm/src/AggPromoteTupleTest.elm (make.* half)
--
--
name: Container construct unboxed_bitmap matches SSA types
phase: MLIR codegen
invariants: CGEN_026
ir: eco.construct.tuple2, eco.construct.tuple3, eco.construct.record, eco.construct.custom
logic: For these ops, the unboxed_bitmap is derived solely from SSA operand MLIR types:
  * A bit is set iff the operand MLIR type is i64, f64, or i32.
  * For tuple2/tuple3, Tuple2ConstructOp/Tuple3ConstructOp::verify recompute the 2-bit-per-slot bitmap from the operand types and reject a different one or an i1 operand (SD-4).
inputs: MLIR with container construction
oracle: Bitmap bits match operand types exactly.
tests: compiler/tests/TestLogic/Generate/CodeGen/UnboxedBitmapTest.elm, test/codegen/sd4_tuple2_unboxed_bitmap_mismatch.mlir, test/codegen/sd4_tuple3_unboxed_bitmap_mismatch.mlir (C++ verifier)
--
--
name: List construct head_unboxed matches SSA type
phase: MLIR codegen
invariants: CGEN_027
ir: eco.construct.list ops
logic: For eco.construct.list:
  * head_unboxed is true iff the SSA head operand MLIR type is i64, f64, or i32.
  * head_kind equals the head operand's type kind (0 boxed, 1 i64, 2 f64, 3 i32); ListConstructOp::verify rejects a mismatch or an i1 head (SD-4).
inputs: MLIR with list construction
oracle: head_unboxed and head_kind match head operand type.
tests: compiler/tests/TestLogic/Generate/CodeGen/UnboxedBitmapTest.elm, test/codegen/sd4_list_head_kind_mismatch.mlir (C++ verifier)
--
--
name: eco.case alternatives terminate with eco.yield
phase: MLIR codegen
invariants: CGEN_028
ir: eco.case ops
logic: Every eco.case alternative region:
  * Terminates with eco.yield only.
  * Any terminator other than eco.yield (e.g. eco.return, eco.jump, eco.crash) is forbidden inside eco.case alternatives.
  * No alternative falls through past the end of a region.
inputs: MLIR with case expressions
oracle: All alternatives terminate with eco.yield; no other terminators allowed.
tests: compiler/tests/TestLogic/Generate/CodeGen/CaseTerminationTest.elm
--
--
name: eco.case tags array length matches alternatives
phase: MLIR codegen
invariants: CGEN_029
ir: eco.case ops
logic: eco.case tags array length equals the number of alternative regions.
inputs: MLIR with case expressions
oracle: Tag count matches alternative count.
tests: compiler/tests/TestLogic/Generate/CodeGen/CaseTagsCountTest.elm
--
--
name: eco.jump targets valid joinpoints
phase: MLIR codegen
invariants: CGEN_030
ir: eco.jump and eco.joinpoint ops
logic: eco.jump target refers to:
  * A lexically enclosing eco.joinpoint with matching id.
  * Jump argument types match the joinpoint block argument types.
inputs: MLIR with joinpoints
oracle: All jumps target valid joinpoints with matching types.
tests: compiler/tests/TestLogic/Generate/CodeGen/JumpTargetTest.elm
--
--
name: Joinpoint IDs are unique within func.func
phase: MLIR codegen
invariants: CGEN_031
ir: eco.joinpoint ops
logic: Within a single func.func:
  * Each eco.joinpoint id is unique.
  * No duplicate IDs that could cause ambiguity during lowering.
inputs: MLIR with multiple joinpoints
oracle: All joinpoint IDs are unique within their function.
tests: compiler/tests/TestLogic/Generate/CodeGen/JoinpointUniqueIdTest.elm
--
--
name: _operand_types required when operands present
phase: MLIR codegen
invariants: CGEN_032
ir: Ops with operands
logic: _operand_types is required and must match SSA operand types:
  * When an op has one or more operands.
  * May be omitted for zero-operand ops.
inputs: MLIR ops
oracle: _operand_types present and correct when operands exist.
tests: compiler/tests/TestLogic/Generate/CodeGen/OperandTypesAttrTest.elm
--
--
name: eco.papCreate has valid arity and captures
phase: MLIR codegen
invariants: CGEN_033
ir: eco.papCreate ops
logic: eco.papCreate requires:
  * arity > 0
  * num_captured equals the number of captured operands
  * num_captured < arity
inputs: MLIR with closure creation
oracle: Arity and capture constraints satisfied.
tests: compiler/tests/TestLogic/Generate/CodeGen/PapCreateArityTest.elm
--
--
name: Generic eco.papExtend result is boxed or i64/f64/i32
phase: MLIR codegen
invariants: CGEN_034
ir: eco.papExtend ops
logic: For every eco.papExtend in generic mode (no remaining_arity):
  * Assert the result type is !eco.value, i64, f64 or i32 - the set PapExtendOp::verify accepts in generic mode.
  * Reject i1: a Bool result is !eco.value (bug SD-8 was the checker accepting i1).
  * A primitive result comes from the call's Mono result type and carries a matching non-zero `_result_kind`.
  For typed-mode papExtend (remaining_arity present), the result follows the callee signature (CGEN_056), which is never i1, so the checker applies the same set there too (SD-8: it used to accept a typed-mode i1; pinned by PapExtendResultCheckerTest.elm); it also requires remaining_arity unless `_call_kind` is generic_apply or segmentation_unknown.
inputs: MLIR with closure application (standard test catalogue)
oracle: Every papExtend result type, generic or typed, is in {!eco.value, i64, f64, i32}; i1 is a violation.
tests: compiler/tests/TestLogic/Generate/CodeGen/PapExtendResultTest.elm (checker compiler/tests/TestLogic/Generate/CodeGen/PapExtendResult.elm)
--
--
name: eco.papCreate arity matches function parameter count
phase: MLIR codegen
invariants: CGEN_051
ir: eco.papCreate ops
logic: eco.papCreate arity attribute must equal the number of parameters of the referenced function:
  * Build a map from function symbol names to their parameter counts.
  * For each eco.papCreate, look up the function and verify arity matches param count.
  * External kernel functions without definitions are skipped.
inputs: MLIR with closure creation
oracle: papCreate arity equals referenced function parameter count.
tests: compiler/tests/TestLogic/Generate/CodeGen/PapArityConsistencyTest.elm
--
--
name: eco.papExtend remaining_arity matches source PAP remaining
phase: MLIR codegen
invariants: CGEN_052
ir: eco.papExtend ops
logic: eco.papExtend remaining_arity must equal the source PAP's remaining arity (before application):
  * Track a map papRemaining from result SSA value → remaining:
    - For eco.papCreate: papRemaining = arity - num_captured (from op attrs).
    - For eco.papExtend: if result still a PAP, papRemaining = remaining_arity - num_new_args.
  * For each eco.papExtend %closure(%args...) { remaining_arity = R }:
    - Look up sourceRemaining = papRemaining[%closure].
    - Require R == sourceRemaining (the source's remaining before this application).
  * Verify: remaining_arity >= num_new_args (no over-application).
inputs: MLIR with closure application
oracle: remaining_arity equals source PAP's remaining; no over-application.
tests: compiler/tests/TestLogic/Generate/CodeGen/PapExtendArityTest.elm
--
--
name: eco.yield only in eco.case alternatives
phase: MLIR codegen
invariants: CGEN_053
ir: eco.yield ops
logic: eco.yield may only appear as the terminator of an eco.case alternative region:
  * eco.yield is forbidden in function bodies.
  * eco.yield is forbidden in joinpoint bodies.
  * eco.yield is forbidden in SCF regions.
  * If eco.yield appears outside an eco.case alternative, it is a codegen bug.
inputs: MLIR with eco.yield ops
oracle: All eco.yield ops are inside eco.case alternative regions.
tests: compiler/tests/TestLogic/Generate/CodeGen/CaseTerminationTest.elm
--
--
name: eco.return forbidden in eco.case alternatives
phase: MLIR codegen
invariants: CGEN_054
ir: eco.case alternative regions
logic: eco.return is forbidden inside eco.case alternative regions:
  * eco.yield is the only legal case-alternative terminator.
  * This prevents accidental non-local exits from within a value-producing case.
  * eco.return appearing in a case alternative is a codegen bug.
inputs: MLIR with case expressions
oracle: No eco.return ops inside eco.case alternatives.
tests: compiler/tests/TestLogic/Generate/CodeGen/CaseTerminationTest.elm
--
--
name: Single eco.type_table per module
phase: MLIR codegen
invariants: CGEN_035
ir: Module structure
logic: Each module has at most one eco.type_table op at module scope.
inputs: MLIR modules
oracle: No duplicate type tables.
tests: compiler/tests/TestLogic/Generate/CodeGen/TypeTableUniquenessTest.elm
--
--
name: eco.dbg type IDs reference valid type table entries
phase: MLIR codegen
invariants: CGEN_036
ir: eco.dbg ops
logic: When eco.dbg carries arg_type_ids:
  * Each referenced type id must refer to a valid entry in the module eco.type_table.
inputs: MLIR with debug info
oracle: All type IDs are valid.
tests: compiler/tests/TestLogic/Generate/CodeGen/DbgTypeIdsTest.elm
--
--
name: eco.case scrutinee type matches case_kind
phase: MLIR codegen
invariants: CGEN_037, CGEN_043
ir: eco.case ops
logic: Scrutinee representation and case_kind agree:
  * case_kind="bool" requires i1 scrutinee.
  * case_kind="int" requires i64 scrutinee.
  * case_kind="chr" requires i32 (ECO char) scrutinee.
  * case_kind="ctor" requires !eco.value scrutinee.
  * case_kind="str" requires !eco.value scrutinee.
inputs: MLIR with various case kinds
oracle: Scrutinee type matches case_kind.
tests: compiler/tests/TestLogic/Generate/CodeGen/CaseScrutineeTypeTest.elm, compiler/tests/TestLogic/Generate/CodeGen/CaseKindScrutineeTest.elm
--
--
name: Kernel calls use types matching the func.func declaration
phase: MLIR codegen
invariants: CGEN_038
ir: func.func is_kernel=true declarations and every eco.call / eco.papCreate / eco.papExtend referencing an Elm_Kernel_* symbol
logic: For every Elm_Kernel_* symbol used anywhere in the module:
  * Build the set of func.func declarations with is_kernel=true keyed by sym_name, value = (function_type inputs, function_type result).
  * For each eco.call whose callee is Elm_Kernel_*: read _operand_types as the canonical operand types and compare them against the decl's inputs; compare the call's single result type against the decl's result. Any mismatch is a violation.
  * For each eco.papCreate whose function attribute is Elm_Kernel_*: read _operand_types as the captured slot types (may be empty when num_captured = 0); assert it equals the decl's inputs prefix of the same length. Any mismatch or out-of-bounds prefix is a violation.
  * For each eco.papExtend whose function attribute is Elm_Kernel_* (current codegen rarely sets this; defensive check): read _operand_types and assert it is a length-bounded prefix of the decl's inputs. Saturated cases (remaining_arity = 0 or absent with full operand list) additionally check the result type against the decl's result.
inputs: MLIR from programs that exercise kernel calls in direct, partial, and saturated forms (the standard test-case corpus drives this via StandardTestSuites.expectSuite).
oracle: Every Elm_Kernel_* reference has operand and result types identical to the matching func.func declaration's function_type.
tests: compiler/tests/TestLogic/Generate/CodeGen/KernelDeclInstanceConsistencyTest.elm
--
--
name: MLIR codegen does not emit allocation ops directly
phase: MLIR codegen
invariants: CGEN_039
ir: MLIR from codegen
logic: No pass and no part of the front end emits:
  * eco.allocate, eco.allocate_string, eco.allocate_closure (eco.allocate_ctor no longer exists).
  * eco.construct.* and related ops lower straight to runtime calls; the allocation ops appear only in hand-written fixtures.
inputs: MLIR before lowering
oracle: No allocation ops in codegen output.
tests: compiler/tests/TestLogic/Generate/CodeGen/NoAllocateOpsTest.elm
--
--
name: _operand_types attribute list matches SSA operand count and types
phase: MLIR codegen
invariants: CGEN_040
ir: Ops with _operand_types
logic: For any operation with _operand_types:
  * Attribute list length equals SSA operand count.
  * Each declared type exactly matches the corresponding SSA operand type (same order).
inputs: MLIR ops
oracle: Perfect correspondence between attribute and SSA types.
tests: compiler/tests/TestLogic/Generate/CodeGen/OperandTypeConsistencyTest.elm
--
--
name: Symbol definitions are unique within module
phase: MLIR codegen
invariants: CGEN_041
ir: Module symbol definitions
logic: Within a module:
  * No two func.func operations may have the same sym_name.
  * No two symbol-bearing ops may define the same symbol.
inputs: MLIR modules
oracle: All symbol definitions are unique.
tests: compiler/tests/TestLogic/Generate/CodeGen/SymbolUniquenessTest.elm
--
--
name: All blocks end with terminators
phase: MLIR codegen
invariants: CGEN_042
ir: MLIR blocks
logic: Every block in every region:
  * Must end with a terminator operation (eco.return, eco.jump, eco.crash, eco.yield, scf.yield, cf.br, cf.cond_br, etc.).
  * Note: eco.case is NOT a terminator; it is a value-producing expression.
  * Each eco.case alternative region must be properly terminated with eco.yield with no fallthrough.
inputs: MLIR from codegen
oracle: All blocks are properly terminated.
tests: compiler/tests/TestLogic/Generate/CodeGen/BlockTerminatorTest.elm
--
--
name: eco.call targets exist and are non-stub
phase: MLIR codegen
invariants: CGEN_044
ir: eco.call and func.func ops
logic: Every eco.call callee must:
  * Resolve to an existing func.func symbol in the module (definition or declaration).
  * Not target placeholder/stub implementations when a non-stub implementation is present.
inputs: MLIR with calls
oracle: All calls target valid, non-stub functions.
tests: compiler/tests/TestLogic/Generate/CodeGen/CallTargetValidityTest.elm
--
--
name: eco.case is NOT a block terminator (value-producing)
phase: MLIR codegen
invariants: CGEN_045
ir: eco.case ops
logic: eco.case is NOT a block terminator:
  * eco.case may appear mid-block as a value-producing expression op.
  * Its result SSA values may be used by subsequent operations in the same block.
  * eco.case produces values, it does not terminate control flow.
inputs: MLIR with case expressions
oracle: eco.case ops produce SSA values and may be followed by other operations.
--
--
name: eco.case produces results via eco.yield
phase: MLIR codegen
invariants: CGEN_046
ir: eco.case ops
logic: For every eco.case:
  * It always produces its results via eco.yield in exactly one selected alternative.
  * Control continues in the enclosing block after the eco.case operation.
  * eco.case has no implicit control-flow exits.
inputs: MLIR with case expressions
oracle: eco.case always produces values; control flows to next op in block.
--
--
name: Decider regions must end with eco.yield
phase: MLIR codegen
invariants: CGEN_047
ir: eco.case alternative regions
logic: Every decider region that becomes an eco.case alternative:
  * Has a non-empty op list whose last op is eco.yield.
  * Codegen never manufactures dummy eco.return terminators to "patch" unterminated decider regions.
  * Hitting a non-eco.yield tail in a case alternative is a codegen bug.
inputs: MLIR with nested cases
oracle: All alternative regions end with eco.yield.
tests: compiler/tests/TestLogic/Generate/CodeGen/CaseTerminationTest.elm
--
--
name: EcoControlFlowToSCF matches value-producing eco.case
phase: MLIR codegen
invariants: CGEN_048
ir: eco.case lowering
logic: The EcoControlFlowToSCF pass:
  * Matches value-producing eco.case regardless of its position in a block.
  * Rewrites it to scf.if or scf.index_switch by translating eco.yield terminators to scf.yield.
  * Replaces the original eco.case results with the SCF op results.
inputs: MLIR during lowering
oracle: Pass correctly converts eco.case to SCF ops with eco.yield -> scf.yield translation.
--
--
name: PAP bitmaps limited to 52 bits
phase: MLIR codegen
invariants: CGEN_049
ir: eco.papCreate and eco.papExtend ops
logic: For PAP ops:
  * unboxed_bitmap attributes are limited to 52 bits.
  * Total captures plus arity must not exceed 52.
  * Number of set bits in unboxed_bitmap equals count of immediate MLIR operand typed operands.
inputs: MLIR with closures
oracle: Bitmap constraints satisfied; bits match operand types.
tests: compiler/tests/TestLogic/Generate/CodeGen/UnboxedBitmapTest.elm
--
--
name: Lambda functions use typed signatures
phase: MLIR codegen
invariants: CGEN_050
ir: Lambda function signatures
logic: Lambda functions:
  * Use typed signatures where capture parameters have actual MonoType mapped to MLIR types.
  * Return types match the body expression type rather than always using eco.value.
  * No internal boxing or unboxing is needed for immediate captures and returns.
inputs: MLIR with lambdas
oracle: Lambda signatures are typed; no unnecessary boxing.
--
--
name: Saturated papExtend result type matches func.func return type
phase: MLIR codegen
invariants: CGEN_056
ir: eco.papExtend ops that represent fully saturated closure applications
logic: For every eco.papExtend that is a saturated call (isSaturatedCall) of some func.func @f:
  * Resolve the target function @f from the eco.papExtend's closure provenance (e.g. via _fast_evaluator or the function attribute on the originating eco.papCreate).
  * Look up @f's func.func signature and extract its result type.
  * Assert the eco.papExtend result MLIR type equals @f's result type.
  * Non-saturated papExtend ops (those producing a PAP, not a final result) are excluded from this check since they always return !eco.value.
  * Generic-mode papExtend (no remaining_arity) is excluded: its result is governed by CGEN_034.
inputs: MLIR with closure applications including both saturated and partial applications
oracle: Every saturated eco.papExtend has a result type matching the callee func.func's return type; any mismatch is a codegen bug. The C++ verifier also checks it where it can see the evaluator (PapExtendOp::verifySymbolUses, SD-8), and PapExtendOp::verify requires !eco.value for a partial typed extend and !eco.value/i64/f64/i32 for a saturated one.
tests: compiler/tests/TestLogic/Generate/CodeGen/PapExtendSaturatedResultTypeTest.elm; E2E test/eco-elm/src/HofResidualPartialTest.elm
--
--
name: Kernel declaration completeness
phase: MLIR codegen
invariants: CGEN_057
ir: func.func declarations, eco.papCreate, eco.papExtend, eco.call ops
logic: For every kernel function symbol (Elm_Kernel_*) referenced in the MLIR module:
  * Build a set of func.func declarations that have is_kernel=true.
  * For each eco.papCreate, check the "function" attribute: if it starts with
    "Elm_Kernel_", assert a matching func.func is_kernel=true declaration exists.
  * For each eco.papExtend, check the "function" attribute (if present): same check.
  * For each eco.call, check the "callee" attribute: if it references an
    Elm_Kernel_* symbol, assert a matching func.func is_kernel=true declaration exists.
inputs: MLIR from programs using kernel functions (List operations, Basics arithmetic,
  String operations, higher-order usage of kernel functions, partial application of kernels)
oracle: Every Elm_Kernel_* symbol referenced in papCreate, papExtend, or eco.call has a
  corresponding func.func declaration with is_kernel=true. Any missing declaration is a
  compiler bug (registerKernelCall + generateKernelDecl pipeline failure).
tests: compiler/tests/TestLogic/Generate/CodeGen/KernelDeclCompletenessTest.elm
--
--
name: Generic apply lowers to eco_apply_closure_eval
phase: MLIR codegen
invariants: CGEN_058
ir: generic-mode eco.papExtend (no remaining_arity) -> LLVM
logic: Lower MLIR containing generic papExtend ops (generic_apply and segmentation_unknown call kinds):
  * Assert the lowered LLVM calls `eco_apply_closure_eval` (not `eco_apply_closure` or `eco_apply_closure_typed`).
  * Assert the op's result type is !eco.value or i64/f64/i32 with a matching `_result_kind` (CGEN_034), passed as `desired_kind`.
  * `_fast_evaluator` / `_capture_abi` on a generic op do not change the lowering.
inputs: test/codegen fixtures with generic apply
oracle: Every generic apply is a call of eco_apply_closure_eval.
tests: test/codegen/papextend_no_realloc.mlir (CHECK: eco_apply_closure_eval)
--
--
name: Generic apply adds no LLVM-side boxing
phase: MLIR codegen
invariants: CGEN_059
ir: generic-mode eco.papExtend -> LLVM; runtime eco_apply_closure_eval
logic: For generic apply:
  * Assert the LLVM IR builds a typed i64 args buffer plus an EvalParamLayout and contains no eco_alloc_int / eco_alloc_float / eco_alloc_char call introduced to box an argument.
  * Assert the runtime re-boxes per layout kind (Int as i64, Float as bitcast f64, Char as zext i32, others as HPointer) when the callee needs boxed values.
  * Front-end boxing happens only for Bool (i1) arguments and for arguments to a known callee whose parameter is !eco.value.
inputs: test/codegen fixtures; runtime unit tests over each layout kind
oracle: No boxing allocation before the call in LLVM; the runtime result matches the boxed semantics.
tests: test/codegen/papextend_no_realloc.mlir (CHECK-NOT @eco_alloc_int/@eco_alloc_float/@eco_alloc_char), test/allocator/EcoApplyClosureTypedTest.cpp, test/allocator/GenericApplyBoxingTest.cpp
--
--
name: Fast closure call capture ABI matches the fast clone prefix
phase: MLIR codegen
invariants: CGEN_CLOSURE_005
ir: saturated typed eco.papExtend with _fast_evaluator and _capture_abi
logic: For each such op:
  * Assert it lowers to a direct call of the fast clone named by `_fast_evaluator`.
  * Assert the `_capture_abi` types equal the leading `$cap` parameter types of that clone; PapExtendOp's verifier rejects a mismatch.
inputs: test/codegen fixtures, one deliberately mismatched
oracle: Matching fixtures lower to a direct call with capture and prefix slots in order; the mismatched fixture fails verification.
tests: test/codegen/fast_dispatch_direct_call.mlir, test/codegen/fast_dispatch_pap_prefix.mlir, test/codegen/pap_simplify_multi_use_fast_evaluator.mlir, test/codegen/invalid_fast_evaluator_capture_abi.mlir (negative)
--
--
name: Only the GC-free propagation stamps gc-leaf on generated functions
phase: MLIR codegen
invariants: CGEN_072
ir: LLVM functions after lowering (gc-leaf-function attrs, eco-gcfree-plan module flag)
logic: For each generated function:
  * In stamp mode (default) the stamps come from EcoGcFreePropagation, the last MLIR pass, which records the `eco-gcfree-plan` flag; `propagateGcFreeLeafAttrs` produces them only for flagless modules (`ECO_GCFREE_MLIR=0`, census) and otherwise is the validate twin.
  * Assert a stamped function's every call is accepted by `llvm::callsGCLeafFunction` or targets another stamped definition; indirect calls, non-gc-leaf declarations and EH constructs poison.
  * Assert no stamped function contains a gc.statepoint after RS4GC (a hard build failure).
inputs: test/codegen fixtures covering plans, markers, covered functions, address-of and mismatches
oracle: Stamps match the plan; a stamped function never needs a statepoint.
tests: test/codegen/gcfree_plan_basic.mlir, gcfree_plan_addressof.mlir, gcfree_plan_covered.mlir, gcfree_plan_local_check.mlir, gcfree_plan_markers.mlir, gcfree_plan_mismatched_breaker.mlir, gcfree_plan_no_marker_row.mlir, gcfree_plan_veq_mismatch.mlir, test/codegen/kernel_gcleaf_stamp.mlir, test/codegen/caphoist_plan_gcleaf_covered.mlir
--

---

## Runtime Heap Phase (HEAP_*)

--
name: Heap objects start with 8-byte header and tag
phase: runtime heap
invariants: HEAP_001
ir: In-memory heap objects
logic: Allocate various heap objects and inspect raw memory:
  * Confirm first 8 bytes are `Header`.
  * Confirm low TAG_BITS represent a valid `Tag` kind.
inputs: Runtime tests with instrumentation or memory dumps
oracle: All heap objects start with a valid header encoding a known tag.
--
--
name: Heap objects are 8-byte aligned
phase: runtime heap
invariants: HEAP_002
ir: Allocated heap object addresses
logic: For many allocations:
  * Assert `address % 8 == 0`.
  * Confirm `getObjectSize` returns sizes rounded up to multiples of 8.
inputs: Runtime allocation tests
oracle: Every object is 8-byte aligned; no odd alignments seen.
--
--
name: Tag is sole discriminator for heap layout
phase: runtime heap
invariants: HEAP_003
ir: GC tracing and size computation
logic: Instrument `getObjectSize` and tracing routines:
  * Confirm they always switch on `Header.tag` and never on other metadata to decide layout.
  * Fuzz with objects of different tags and ensure correct behavior.
inputs: Runtime tests across all object kinds
oracle: Tag fully determines layout handling; no hidden layout side channels.
--
--
name: Adding a heap type requires full GC updates
phase: runtime heap
invariants: HEAP_004
ir: Tag enum, heap structs, GC code
logic: Meta-test:
  * Introduce a synthetic new Tag in a feature branch and enforce that tests fail unless `Tag` enum, C++ struct, `getObjectSize`, `scanObject`, and `markChildren` are updated.
  * Maintain a checklist-based or static-analysis-based test ensuring each Tag kind has corresponding GC handlers.
inputs: Build-time tests and CI rules
oracle: It is impossible to add a Tag without updating all required GC logic.
--
--
name: No old-to-young pointers in heap
phase: runtime heap
invariants: HEAP_005
ir: Heap graph during GC
logic: Construct long-lived data and new allocations:
  * During GC, scan for pointers from the old generation to the young generation (nursery or region extents plus YLOS).
  * Assert none exist; if any found, the build aborts.
  * In ECO_HEAP_VALIDATE builds this runs in production: an old-gen walk every 64th minor (NurseryRegion.cpp), `validatePromotedHaveNoYoungChildren` (NurserySpace.cpp) and the tenure check (NurseryTenure.cpp); the P1 census (P1Census.cpp) catches writes into old objects, the premise of the rule.
inputs: Generational heap runtime tests; validate-build unit, E2E and stress runs
oracle: Heap graph never has old->young edges, matching Elm immutability assumptions.
tests: the ECO_HEAP_VALIDATE gate (build-validate unit tests + E2E + GC-pressure stress); TLA+ invariant `NoOldToYoung` in test/tla/M1-snapshot-mark/SnapshotMark.tla (with a mutant in test/tla/models.txt)
--
--
name: Forwarding pointers are GC-only
phase: runtime heap
invariants: HEAP_006
ir: Tag_Forward objects
logic: While GC is running:
  * Validate objects with `Tag_Forward` (and BUSY words) appear only during collection, and in region mode only on eden and builder-area objects.
  * Survivor-extent forwarding during tenuring lives in the extent's shadow table, never in a header.
  * Immediately after GC, verify no live object has `Tag_Forward`.
inputs: GC instrumentation tests
oracle: Forwarding pointers never escape into mutator-visible execution; tag is transient.
tests: TLA+ models test/tla/M3-minor-forwarding/ (MinorForwarding.tla) and test/tla/M5-tenuring/, each with a MAPPING.md to the code
--
--
name: One mutator per process; each heap has a single owning thread
phase: runtime heap
invariants: HEAP_007
ir: ThreadLocalHeap regions
logic: In multi-threaded tests:
  * Assert `initThread` aborts on a second live mutator unless `Allocator::allowMultipleMutators(true)` (every build).
  * Assert a heap used by a non-owner aborts in validate builds (`ThreadLocalHeap::owner_`).
  * Assert no cross-thread heap pointers are created and each mutator only runs GC on its own heap.
  * Fork contract: in a forked child only the forker's heaps are live.
inputs: Concurrency tests; fork harness
oracle: Ownership is exclusive; no cross-thread heap references or GC operations.
tests: test/allocator/ConcurrencyRegisterTest.cpp (testCR012Forbid, testCR012OptIn), test/gc-heap-tsan/fork_harness.cpp
--
--
name: An HPointer word is the raw heap address
phase: runtime heap
invariants: HEAP_008
ir: HPointer representation
logic: For heap-pointer HPointer values:
  * Verify the 64-bit word equals the raw absolute 8-byte-aligned address (the `ptr` field begins at bit 3; no `heap_base` term, no shift).
  * Verify every address is below 2^43, and that header forwards store addr>>3.
  * Confirm conversions to/from raw pointers only reinterpret the word.
inputs: Runtime tests involving pointer conversions
oracle: The word and the address are bit-identical for every heap pointer.
tests: test/allocator/HPointerLayoutTest.cpp
--
--
name: HPointer is the only heap reference type
phase: runtime heap
invariants: HEAP_009
ir: C++ and runtime APIs
logic: Static and dynamic analysis:
  * Ensure all heap references are typed as `HPointer` or `uint64_t`-encoded HPointer.
  * Enforce use of `fromPointer` / `toPointer` or Allocator helpers to convert; prohibit treating them as `void*`.
inputs: Codebase checks and runtime assertions
oracle: No direct raw pointer arithmetic or casts for heap values; HPointer is canonical.
--
--
name: The three embedded constants have ptr_ind set
phase: runtime heap
invariants: HEAP_010
ir: HPointer constants
logic: Inspect `False`, `True` and the merged Empty (`Unit`, `EmptyRec`, `Nil`, `Nothing`, the empty String):
  * Confirm False is word 0x4 (constant 0), True 0x5, and every empty form is 0x6.
  * Confirm they are classified by `ptr_ind`, not by `constant != 0`.
  * Assert they are never heap-allocated and not traced by GC.
inputs: Runtime tests and constant table inspection
oracle: All listed constants are embedded HPointer words with ptr_ind set.
tests: test/allocator/HPointerLayoutTest.cpp
--
--
name: Allocation may move all nursery objects
phase: runtime heap
invariants: HEAP_011
ir: Allocation behavior and object movement
logic: During stress tests:
  * Trigger minor GCs via `ThreadLocalHeap::allocate` or `Allocator::allocate`.
  * Track object addresses before and after allocation; verify many nursery objects move.
  * Ensure code never relies on object addresses remaining stable across allocation.
inputs: GC-heavy runtime tests
oracle: Minor GCs are allowed at any allocation point and may move all nursery objects.
--
--
name: isInHeap's bounds check is heap_base + heap_reserved
phase: runtime heap
invariants: HEAP_012
ir: isInHeap implementation
logic: Unit-test `isInHeap`:
  * Construct pointers exactly at `heap_base`, `heap_base + heap_reserved - 1`, and just outside.
  * Confirm behavior matches an O(1) bounds check over that range.
inputs: Synthetic pointers in runtime tests
oracle: Any pointer in the unified heap address range is treated as a potential heap object.
--
--
name: Tag must match object struct at allocation
phase: runtime heap
invariants: HEAP_013
ir: Allocation and object layout
logic: For each allocation:
  * Check that the Tag passed to `Allocator::allocate` matches the struct written at that address.
  * GC's `getObjectSize` and tracing for that tag must successfully interpret the memory.
inputs: Tagged allocations across all heap object types
oracle: No mismatch between header.tag and in-memory structure; mismatches cause explicit failures.
--
--
name: Embedded constants are non-heap and not traced
phase: runtime heap
invariants: HEAP_014
ir: HPointer ptr_ind handling
logic: For HPointer values with `ptr_ind` set (False has `constant == 0`, so `constant != 0` is the wrong test):
  * Assert `isConstantBits` holds for False, True and Empty, and fails for null and heap pointers.
  * Assert allocator and resolver treat them as non-heap (`Allocator::resolve` asserts `ptr_ind == 0`).
  * Confirm GC and debug printing never attempt to trace or resolve them as heap addresses.
inputs: Runtime tests involving embedded constants
oracle: Embedded constants behave as value-like handles, not heap objects.
tests: test/allocator/HPointerLayoutTest.cpp
--
--
name: Header tag and struct layout match runtime type
phase: runtime heap
invariants: HEAP_015
ir: Heap layout by type
logic: For each runtime type (Tuple, Cons, Record, Custom, etc.):
  * Allocate values and inspect Tag and in-memory struct layout.
  * Assert no value of List/Tuple/Record is represented using `Custom` struct.
  * Tag and physical layout must always match the declared type.
inputs: Runtime allocation tests for each type category
oracle: TypeLayout invariant holds; no mixing of representations.
--
--
name: Runtime exports use HPointer-encoded uint64_t
phase: runtime heap
invariants: HEAP_016
ir: eco_alloc_* and heap APIs
logic: For all `eco_alloc_*` and heap functions:
  * Check they return `uint64_t` where `constant == 0` for heap objects.
  * Functions receiving heap objects must take `uint64_t` and use `Allocator::resolve` internally.
inputs: Runtime API tests
oracle: No function leaks raw pointers; all heap values use the HPointer encoding.
--
--
name: No null pointers in Elm heap
phase: runtime heap
invariants: HEAP_017
ir: Pointer values
logic: Throughout runtime:
  * Assert allocations never return `null`; treat any such result as out-of-memory.
  * Treat `HPointer{ptr == 0, constant == 0}` as a valid heap offset 0, not null.
inputs: Runtime stress tests, including low-memory simulations
oracle: Null pointer never used as a value; special HPointer(0,0) is treated as a real address.
--
--
name: Elm values are acyclic at runtime
phase: runtime heap
invariants: HEAP_018
ir: Value graphs
logic: For arbitrary Elm values:
  * Traverse the object graph following references; verify traversal always terminates without cycle detection.
  * Attempt to construct cyclic values via recursive lets; ensure language semantics disallow them at compile time.
inputs: Runtime tests over complex nested structures
oracle: Traversals terminate without cycle handling; no cycles observable in runtime graphs.
--
--
name: Unboxed bitmap correctly marks primitive slots
phase: runtime heap
invariants: HEAP_019
ir: Heap container objects and GC
logic: For `Custom`, `Cons`, `Record` objects:
  * Verify `header.unboxed` bits correctly identify which slots are unboxed primitives.
  * GC tracing must skip unboxed slots and follow only boxed HPointers.
  * Debug printing must distinguish unboxed primitives from pointers.
inputs: Runtime allocations with mixed boxed/unboxed fields
oracle: Bitmap and actual contents match; GC and utilities behave correctly.
--
--
name: String forms; equality and compare never flatten
phase: runtime heap
invariants: HEAP_025
ir: Heap strings in all six forms
logic: Build the same logical strings in each form: Tag_String leaf, Tag_StringRope, Tag_StringSlice, Tag_LargeStringHeader (payload >= large_object_threshold), Tag_StringUtf8Leaf and Tag_StringUtf8View:
  * Assert `header.size` is the logical UTF-16 length in every form.
  * Assert `equal` and `compare` agree for every pair of forms (same and different contents, prefixes, mixed UTF-8/UTF-16) and never flatten either operand.
  * ASCII literals from compiled code are interned Tag_StringUtf8Leaf leaves; other compiled allocations are Tag_String leaves.
inputs: Runtime unit tests constructing each form directly
oracle: Results depend only on the logical contents, never on the form; no operand changes form.
tests: test/allocator/StringFormsCompareTest.cpp; also test/allocator/Utf8StringTest.cpp, StringOpsTest.cpp, HeapHelpersTest.cpp
--
--
name: Zero-capture closures are interned with the HEAP_078 packed word
phase: runtime heap
invariants: HEAP_033
ir: eco.papCreate lowering; eco_intern_closure0
logic: For each papCreate with num_captured == 0, no self_capture_indices and arity <= 20:
  * Assert the lowering calls `eco_intern_closure0` with a compile-time packed word in the HEAP_078 layout (n_values | max_values<<11 | result_kind<<22 | kinds<<24).
  * Assert every other papCreate allocates a fresh closure.
  * Assert two creates of the same wrapper return the same permanent object.
inputs: test/codegen fixtures with primitive- and boxed-returning wrappers
oracle: Interned closures are immutable singletons per wrapper; the packed word agrees at every call site.
tests: test/codegen/wrapper_primitive_return_int.mlir, wrapper_primitive_return_float.mlir, wrapper_primitive_return_char.mlir, wrapper_boxed_return_boxes_primitive.mlir, test/codegen/make_closure_packed_word.mlir
--
--
name: Over-saturated eval chains stages and stays GC-safe
phase: runtime heap
invariants: RUNTIME_CLOSURE_004
ir: eco_apply_closure_eval
logic: Build a closure whose first stage returns a closure for a second stage, and apply more args than the first stage takes, with mixed slot kinds (Int, Float, Char, boxed):
  * Assert eval saturates stage one, then recurses on the intermediate with the trailing args and a sub-layout of their kinds.
  * Force a GC between the stages and assert the intermediate and the boxed trailing args survive (the callee roots the intermediate with ecoRoot1Push; the caller's pushRootsByKinds roots the args).
  * Assert the final result for both a boxed and a primitive desired_kind.
inputs: Runtime unit test with hand-built closures
oracle: The chained result equals applying the stages one at a time; no stale pointer after the forced GC.
tests: test/allocator/EcoApplyClosureEvalChainTest.cpp
--

---

## Bytes Fusion Reification Phase (BFUSE_*)

--
name: Decoders fuse all-or-nothing; encoders may fuse around opaque parts
phase: bytes fusion
invariants: BFUSE_001
ir: Fused kernels
logic: A fused kernel is emitted only when the structure can be statically resolved; otherwise the interpreter path is used:
  * Decoders are all-or-nothing: any dynamic or opaque part rejects the whole decoder.
  * An encoder subtree the reifier does not recognise becomes an `EOpaque` leaf, written through the kernel's own walkers (BFOPS_037); an encoder whose single node is opaque is not fused.
inputs: Programs with encoders/decoders, including an encoder with an opaque part
oracle: Decoder fusion is total or absent; encoder fusion may be partial, with opaque parts delegated.
tests: test/eco-mlir/src/FusionPartialOpaqueTest.elm
--
--
name: Dynamic encoders/decoders rejected from fusion
phase: bytes fusion
invariants: BFUSE_002
ir: Fusion decisions
logic: Any encoder or decoder whose structure depends on runtime values causes fallback to interpreter.
inputs: Programs with dynamic encoding
oracle: Runtime-dependent structures are not fused.
--
--
name: Let-bound encoders/decoders must be fully resolvable
phase: bytes fusion
invariants: BFUSE_003
ir: Let bindings with encoders
logic: Let-bound encoders and decoders are reified only if fully resolvable at compile time:
  * Partially resolvable let bindings cause the entire fusion to be rejected.
inputs: Programs with let-bound encoders
oracle: Partial resolution causes fallback.
--
--
name: Reification preserves operation order
phase: bytes fusion
invariants: BFUSE_004
ir: Fused kernel operation sequence
logic: The sequence of encode or decode steps in the fused kernel matches the order specified in the source program.
inputs: Multi-step encoders/decoders
oracle: Order is preserved exactly.
--
--
name: Reification inspects only static structure
phase: bytes fusion
invariants: BFUSE_005
ir: Fusion analysis
logic: Reification inspects structure only, never runtime values:
  * Fusion decisions are based solely on static shape of encoder/decoder AST.
inputs: Programs with encoders
oracle: No runtime value inspection in fusion decisions.
--

---

## Bytes Fusion Ops Phase (BFOPS_*)

Note: See invariants.csv for the full list of BFOPS invariants (BFOPS_001 through BFOPS_039).
These cover cursor state, SSA threading, encoder/decoder bounds checking, lowering, and ABI rules.

--
name: Fused kernels make only the allowed kernel calls
phase: bytes fusion
invariants: BFOPS_037
ir: LLVM IR of fused encoders/decoders
logic: Inspect the lowered fused kernels:
  * The only calls are `elm_encoder_size` / `elm_encoder_write_into` for opaque encoder parts and the `List.reverse` kernel at the end of a list decoder.
  * Everything else is inlined.
inputs: Programs with fused encoders (with and without opaque parts) and list decoders
oracle: No other interpreter or kernel call inside a fused kernel.
tests: test/eco-mlir/src/FusionPartialOpaqueTest.elm (pins the elm_encoder_write_into delegation)
--
--
name: No raw cursor pointer is live across a GC point
phase: bytes fusion
invariants: BFOPS_039
ir: span ops (eco.span.*, eco.string.utf8_decode) before SpanToLLVM's conversion; LLVM IR of fused kernels
logic: Make a GC happen while cursors are live and check the bytes:
  * Explicit minor GCs (and fresh nursery allocations that reuse the evacuated memory) between decoder cursor reads, before an eco.span.extract and between encoder writes must leave every read and write correct, for a nursery buffer and for one above the large-object threshold.
  * A fused list encoder whose per-item value allocates must produce the same bytes as the values computed directly, across many minor GCs (re-derived cursor plus builder bit).
  * An encoder written across a GC point gets elm_bytebuffer_builder_begin after its allocation and elm_bytebuffer_builder_end after its eco.span.finish.
  * A cursor with no known buffer, or one used inside a collecting loop it is not threaded through, is a compile error.
inputs: Hand-written span fixtures; an Elm program with a fused length-prefixed list encoder
oracle: Correct bytes; rejection fixtures fail with the BFOPS_039 diagnostic.
tests: test/span-codegen/span_cursor_survives_minor_gc.mlir, test/span-codegen/span_alloc_large_gc_reads.mlir, test/span-codegen/span_finish_after_gc.mlir, test/eco-mlir/src/BytesFusedEncodeCursorSurvivesGCTest.elm, test/span-codegen/span_cursor_gc_unknown_buffer_rejected.mlir, test/span-codegen/span_cursor_gc_loop_outer_cursor_rejected.mlir
--

---

## Cross-Phase Invariants (XPHASE_*)

--
name: Layout consistency across MonoGraph, MLIR, and runtime
phase: cross-phase (monomorphization -> MLIR -> runtime)
invariants: XPHASE_001
ir: RecordLayout, TupleLayout, CtorLayout, eco.construct attrs, C++ structs
logic: For records/tuples/custom types:
  * Compare `RecordLayout` / `TupleLayout` / `CtorLayout` to eco.construct's `tag`, `size`, and `unboxed_bitmap`.
  * Check generated MLIR objects match the C++ `Custom` and `Record` struct layouts at runtime via allocation/inspection.
inputs: MonoGraph, generated MLIR, running heap
oracle: Exact agreement on field counts, ordering, sizes, and unboxing between all three layers.
--
--
name: eco.value pointers obey runtime heap invariants
phase: cross-phase (codegen -> runtime)
invariants: XPHASE_002
ir: MLIR `!eco.value`, HPointer-based heap
logic: For all boxed values from MLIR:
  * Ensure they are valid HPointer-based heap objects (8-byte aligned, header first, valid tag).
  * Confirm MLIR never produces boxed values that violate heap invariants (misaligned or missing header).
inputs: End-to-end programs with heavy boxing/unboxing and GC
oracle: Every eco.value corresponds to a well-formed heap object; heap and IR representations remain consistent.
--
--
name: CallInfo flows unchanged to MLIR
phase: cross-phase (GlobalOpt -> MLIR codegen)
invariants: XPHASE_010
ir: MonoGraph from GlobalOpt to MLIR codegen
logic: Structural verification by code inspection:
  * MLIR codegen only pattern-matches on MonoCall
  * It never constructs MonoCall expressions
  * It never uses defaultCallInfo
  * Therefore CallInfo values from GlobalOpt pass through unchanged
inputs: Code review
oracle: No MonoCall construction or defaultCallInfo usage in MLIR codegen.
verification: structural (code inspection)
--
--
name: Types preserved except MFunction canonicalization
phase: cross-phase (Monomorphization -> GlobalOpt)
invariants: XPHASE_011
ir: MonoTypes before/after GlobalOpt
logic: Compare MonoTypes before and after GlobalOpt:
  * MFunction types may be canonicalized (nested -> flat per GOPT_001)
  * No other type changes allowed
  * No type information lost
inputs: Monomorphized graphs before/after GlobalOpt
oracle: Type mutations are limited to documented canonicalization.
tests: REMOVED. compiler/tests/TestLogic/CrossPhase/TypeConsistencyTest.elm no longer exists; no replacement checker.
--
--
name: Passes never drop, merge or move Debug-bearing expressions
phase: cross-phase (GlobalOpt)
invariants: OPT_DEBUG_ORDER_001
ir: MonoGraph before/after CSE, inlining, CAF dedupe and CAF hoisting
logic: With CAF hoisting enabled:
  * Build closed subtrees that call `Debug.log` directly, through a global, and through a global that calls such a global.
  * Run CafHoist and assert none of them is hoisted (all counted in `skippedDebug`) and their bodies are unchanged; the Debug check is transitive (`CsePurityRun.analyze`'s `safeSpecs`), as in CSE.
  End to end on the default pipeline: Debug.log output keeps source order and is never dropped.
inputs: Hand-built graphs; E2E programs with Debug.log
oracle: No Debug-bearing expression is moved into a CAF, merged or dropped.
tests: compiler/tests/Compiler/MonoOpt/CafHoistTest.elm (hoisting on), test/elm/src/DebugLogOrderingTest.elm, test/elm/src/DebugLogNoDropTest.elm
--

---

## Forbidden Invariants (FORBID_*)

These invariants specify what NOT to do. Each defines an assumption that must NOT be made.

--
name: No SSA-to-heap-layout assumption
phase: cross-phase
invariants: FORBID_REP_001
logic: No phase may assume that an SSA operand of immediate MLIR operand type corresponds to an unboxed field in any heap object unless an explicit layout bitmap is consulted.
--
--
name: No ABI-to-heap-layout assumption
phase: cross-phase
invariants: FORBID_REP_002
logic: No phase may assume that a value passed as a pass-by-value MLIR type at an ABI boundary is stored as an unboxed field in heap objects or closures.
--
--
name: No SSA-ABI assumption
phase: cross-phase
invariants: FORBID_REP_003
logic: No phase may assume that SSA operand representation implies ABI calling convention or vice versa except where explicitly specified by REP_ABI invariants.
--
--
name: No pointer range checks for constants
phase: runtime heap
invariants: FORBID_HEAP_001
logic: No code may distinguish heap pointers from constants using address range checks or null tests; only HPointer constant bits and header tags may be used.
--
--
name: No HPointer arithmetic except via helpers
phase: runtime heap
invariants: FORBID_HEAP_002
logic: No code may perform arithmetic on HPointer values except via allocator helpers or runtime APIs.
--
--
name: Bool must be !eco.value in heap and closures
phase: cross-phase
invariants: FORBID_CLOSURE_001
logic: No phase may assume that Bool values are captured, stored, or passed as immediate operands outside SSA control-flow contexts; Bool must be represented as !eco.value in heap and closures.
--
--
name: Closure layout from SSA types only
phase: cross-phase
invariants: FORBID_CLOSURE_002
logic: No phase may infer closure capture layout from MonoType or source type alone; layout must be derived from SSA operand MLIR types and recorded bitmaps.
--
--
name: No Tag-only layout assumption
phase: runtime heap
invariants: FORBID_LAYOUT_001
logic: No code may assume a heap object's field layout based solely on its Tag without consulting the corresponding layout metadata.
--
--
name: No implicit layout sharing
phase: monomorphization
invariants: FORBID_LAYOUT_002
logic: No phase may assume that two structurally equal source types share layout unless their RecordLayout or TupleLayout identifiers are equal or explicitly canonicalized.
--
--
name: No boxing removal without proof
phase: typed optimization
invariants: FORBID_OPT_001
logic: No optimization may remove boxing or unboxing operations unless representation equivalence is proven under the active representation model.
--
--
name: No direct heap access in generated code
phase: cross-phase
invariants: FORBID_OPT_002
logic: No generated code may access heap object internals directly except inside designated runtime helpers.
--
--
name: No implicit control-flow fallthrough
phase: MLIR codegen
invariants: FORBID_CF_001
logic: No control-flow construct may assume implicit fallthrough:
  * All region exits must be explicit terminators.
  * All eco.case alternatives must explicitly terminate with eco.yield.
  * Relying on fallthrough behavior is forbidden.
--
--
name: Debug code uses same tracing as GC
phase: runtime heap
invariants: FORBID_DBG_001
logic: Debug and inspection code must not assume access to raw heap layouts and must use the same tracing logic as GC.
--
--
name: No unstated representation assumptions
phase: cross-phase
invariants: FORBID_META_001
logic: No phase may rely on representation properties that are not explicitly stated in a REP_* invariant.
--
