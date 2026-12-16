# 03: Automatic widening

An optional extension, for eco/core modules only. Without it (02 alone), mixing widths needs an
explicit conversion. With it, values widen implicitly where widening is lossless and the meaning is
unambiguous.

Soundness, in the sense of never producing a value of the wrong type, is the easy part. The hard
part is **coherence**: the program must mean one thing whatever order the type checker solves its
constraints in.

## Why "cast wherever the types mismatch" is incoherent

Elm's unification is order-independent: any solving order reaches the same principal type. A rule
that says "two different concrete number types get a widening instead of an error" depends on what
is already resolved when the solver reaches each site:

```elm
both i8 i16 =                     -- i8 : Int8, i16 : Int16
    \a -> ( a + i8, a + i16 )       -- the lambda-bound a starts unresolved
```

- If the solver visits `a + i8` first, `a` becomes `Int8`, and at the second site `a` is widened to
  `Int16`.
- In the other order `a` becomes `Int16`, and the first addition happens at `Int16` instead.

Same program, different overflow behaviour. Every rule below exists to remove this order
dependence.

## The design: coercive subtyping on numeric atoms

This is the approach of Traytel, Berghofer and Nipkow, *Extending Hindley-Milner Type Inference
with Coercive Structural Subtyping* (APLAS 2011): subtype constraints between atomic types,
solved after unification.

### W1. The widening order: lossless only, ints and floats apart

```
Int8  → Int16 → Int32 → Int        Float32 → Float
Word8 → Word16 → Word32 → Int
Word8 → Int16,  Word16 → Int32
```

- **No implicit int → float.** Allowing `Int32 → Float` breaks the order: `{Int32, Word32}` would
  have two minimal common supertypes, `Int` and `Float`, and no unique join. Mixing ints and floats
  keeps needing `toFloat`, exactly as in Elm.
- **Nothing lossy is implicit.** `Int` has no implicit path to `Float`, and narrowing is always
  explicit.

With these restrictions every pair of int types has a unique join (`Int16 ⊔ Word16 = Int32`,
`Int32 ⊔ Word32 = Int`, `Int8 ⊔ Word16 = Int32`), and a pair with no join (`Int ⊔ Float32`,
`Int16 ⊔ Float32`) is a type error.

### W2. Shallow only

Widening applies only to a bare numeric value. It never applies inside a type constructor
(`List Int8` is not `List Int16`; nor `Maybe`, `Dict`, tuples or record types) or to a function
type (`Int8 -> a` is not `Int16 -> a`).

- Elm has no variance machinery, and should not grow one for this.
- Widening a container is an O(n) copy hidden in the program.
- Widening a function needs a hidden wrapper closure.

This is the main limit on convenience, and it is the right one.

### W3. Flow sites

A **flow site** is a place where a value moves into a position whose type is known separately. At
a flow site the constraint is `actual ≤ expected` instead of `actual = expected`:

1. a function argument against the parameter type;
2. a value against its annotation (definition, `let`, or module-level);
3. each `if` / `case` branch against the expression's result;
4. each list-literal element against the element type;
5. a record field or constructor argument at construction;
6. a record field in a record update (`{ r | count = v }`): the field type is fixed by `r`, so this
   is a bare value flowing into a known type, like an argument;
7. a function body against its declared return type.

Everything else stays equality: type arguments, patterns, an unannotated `let`, operator sections
passed as values.

### W4. Solving in phases

1. **Equalities.** Run ordinary unification on the `=` constraints to a fixpoint, holding every
   `≤` pending. Order-independent, as now.
2. **Demote non-numeric edges.** Any pending `α ≤ β` with a side that is still a plain
   unconstrained variable, or a non-numeric type, becomes `α = β`. Return to phase 1 until nothing
   changes.
3. **Least solution.** What remains are constraints between numeric atoms and numeric-class
   variables over a finite order. Solve:
   - a variable with concrete lower bounds is the **join** of them (an error if there is none);
   - a variable with no concrete lower bounds (a literal, or a `toInt` result) is the **meet of its
     upper bounds** (an error if there is none);
   - a variable with no bounds at all is left for defaulting (02).

   Computed as a fixpoint: start every variable at ⊥, raise each to the join of its lower bounds
   until stable, then give the variables still at ⊥ the meet of their (now resolved) upper bounds.
4. **Insert widenings.** Wherever a solved flow edge has `S < T`, insert a widening node into the
   typed AST.

The least solution of monotone constraints over a finite lattice is unique, so the result does not
depend on solving order: the example at the top now has one answer (phase 2 equates the unconstrained `a` with
both additions' types, which then join at `Int16`; see 04, "Coherence"). Eco's monomorphizer already uses this shape
for `number` (quiescence, then one closing pass), so the pipeline shape is familiar.

### W5. Generalization

A `let` or top-level definition that still has pending numeric `≤` constraints when it is
generalized has them turned into `=` first. A polymorphic numeric function is therefore inferred
exactly as now: inside `f : int -> int -> int` the two arguments must be equal. Elm generalizes
non-function `let`s too (it has no value restriction), so `let a = 5 in …` stays polymorphic and is
instantiated separately at each use, as today. Each call
instantiates fresh variables, so callers still get widening:

```elm
f i8 i16    -- α ≥ Int8, α ≥ Int16  ⇒  α = Int16
```

Keeping constraint sets in type schemes, as MLsub does (Dolan and Mycroft, *Polymorphism, Subtyping
and Type Inference in MLsub*, POPL 2017), would be more general, but it gives unreadable inferred
types and error messages, against Elm's design.

## Semantics: work happens at the join of the inputs

The least solution makes an operation happen at the join of its inputs, not at the width of the
destination:

```elm
z : Int32
z = x + y    -- x, y : Int8, both 100  ⇒  added at Int8, wraps to -56, then widened
```

C and Java instead promote all arithmetic to at least 32 bits. That avoids this surprise, but then
`b = b + 1` on an `Int8` needs an explicit narrowing (Java's `(byte)(b + 1)`). This design keeps
"operate at the join": it is predictable, wrapping is already eco's overflow model, and the
alternative makes narrow types tiresome. To choose a wider width, widen an input explicitly
(`toInt x * 2`, 04).

Other consequences:

- `==` and `compare` across widths compare at the join; widening is lossless, so the comparison is
  correct by value.
- Literals are unchanged (polymorphic `number`, like Go's untyped constants); the range check after
  monomorphization still applies.

## Compatibility

When a program uses only `Int` and `Float` there is no widening edge between any two types, so
every `≤` reduces to `=` and inference is exactly Elm's. Together with the namespaced cores (01),
existing code cannot be affected.

## Cost

- **Type checker:** a deferred `≤` constraint form; phases 2 and 3 of W4; a widening node in
  TypedCanonical. Monomorphization and codegen see only explicit widenings, which lower to
  `arith.extsi`, `arith.extui` and `arith.extf`.
- **Error messages:** "no common type for `Int` and `Float32`", and "cannot widen inside `List`",
  with the explicit fix.

## Prior art

Rust, Haskell, OCaml, Elm, Kotlin and Swift allow no implicit numeric conversion; Scala deprecated
its lossy widenings (`Int → Float`, `Long → Double`). The restricted lossless, shallow version here
avoids the reasons they gave, but it is still more than mainstream languages with full type
inference offer. Hence the recommendation in 06: ship explicit conversions first, and add this only
once real eco/core code shows the friction. It is additive to the solver, so it can come later
without redesign.
