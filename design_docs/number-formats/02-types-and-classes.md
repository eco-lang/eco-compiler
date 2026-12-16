# 02: Numeric types and classes in eco/core

Everything in this file applies only to modules built on eco/core (01).

## Types

| Class | Types |
|---|---|
| `int` | `Int8`, `Int16`, `Int32`, `Int` (64-bit), `Word8`, `Word16`, `Word32` |
| `float` | `Float32`, `Float` (64-bit) |

`Int` and `Float` keep their names and stay the defaults, so declared values and existing
annotations read as before. `Word64` is deferred: it is the only type that needs a new unboxed
kind (05), because unsigned 64-bit comparison differs from signed.

## The class lattice

```
            comparable
                |
              number
             /      \
           int      float
```

A type variable carries at most one class, as today. Treat each class as the set of types it
allows; then:

**Two flexible variables meet** at the intersection:

| ⊓ | `number` | `int` | `float` | `comparable` | `appendable` / `compappend` |
|---|---|---|---|---|---|
| `int` | `int` | `int` | ⊥ | `int` | ⊥ |
| `float` | `float` | ⊥ | `float` | `float` | ⊥ |

**A rigid variable with class R absorbs a flexible one with class F iff R ⊆ F.** A rigid `int`
absorbs a flexible `number` or `comparable`; a rigid `number` does not absorb a flexible `int`.
This is the rule the existing `combineRigidSupers` already follows for `number` and `comparable`
(`compiler/src/Compiler/Type/Unify.elm:706-711`).

**A type meets a class** iff it is a member: `Int16` against a flexible `int` merges; against
`float`, mismatch. `atomMatchesSuper` (`Unify.elm:716-731`) gains the new types and classes.

## Naming

In Elm a variable is constrained to `number` when its name **starts with** `number`
(`Compiler.Core.Name.isNumberType`). The same prefix rule for `int` would break real code:
stil4m/elm-syntax uses a type variable called `intermediate` (`ParserFast.elm:2802`,
`Elm/Parser/Expression.elm:1277`).

Since elm/core code keeps Elm's rules (01), that package is never affected. For eco/core the rule
is still tightened so that ported code does not trip it:

**Rule N1.** In an eco/core module, a type variable is constrained to `int` (or `float`) iff its
name is exactly `int` (`float`), or that followed by digits or `_` and anything
(`int`, `int2`, `int_a`, `float_out`). `number`, `comparable`, `appendable` and `compappend` keep
their prefix rule, so existing code means the same.

## Literals

- An integer literal, decimal or hex, is a fresh `number` variable, as in Elm.
- A float literal is a fresh **`float`** variable (in Elm it is `Float`). So `1.5 : Float32`
  works, and an unannotated `pi = 3.14159` has the polymorphic type `float`.
- **Range check after monomorphization.** Once a literal's type is concrete it must fit:
  `300 : Int8` is a compile error. A float literal is rounded to nearest for `Float32`, with no
  error. The error points at the call site that chose the type (01, rule T5).

## Defaulting

At Prune, after the specialization fixpoint: a leftover `int` variable becomes `Int`, `float`
becomes `Float`, and `number` becomes `Int` as today. It needs the same quiescence-before-defaulting
discipline that `number` got (MONO_028, `plans/number-quiescence-symmetric-join-experiment.md`).
Defaulting one variable can expose another (`round (toFloat n)` with nothing else constraining the
types), so defaulting iterates to a fixpoint in a fixed order: `float` variables first (their
choices feed `round` and friends), then `int`, then `number`.

## Basics signatures

| Unchanged from Elm | eco/core |
|---|---|
| `(+) (-) (*) (^)`, `negate`, `abs` : `number` | `(/) : float -> float -> float` |
| `compare (<) (>) (<=) (>=) max min` : `comparable` | `(//) modBy remainderBy : int -> int -> int` |
| `clamp : number -> number -> number -> number` | `Bitwise.*` : `int -> int -> int` (shifts take `Int`) |
| | `toFloat : int -> float` (two independent variables) |
| | `round floor ceiling truncate : float -> int` |
| | `sqrt sin cos tan logBase … : float -> float` |
| | `pi e : float` |
| | `isNaN isInfinite : float -> Bool` |
| | `String.fromInt : int -> String`, `String.fromFloat : float -> String` |

**Sizes and indices stay concrete `Int`:** `List.length`, `String.length`, `Array.get`,
`Array.length`, `Char.toCode`, `Bitwise` shift amounts. Making them polymorphic would put
defaulting on almost every program for no benefit.

**Open:** `String.toInt` could return `Maybe Int` or `Maybe int` with a range-checked parse.

## Conversions

Explicit conversions between widths:

- `toInt : int -> int2`: wrapping (two's complement truncation or sign/zero extension).
- `toIntChecked : int -> Maybe int2`: `Nothing` when the value does not fit.
- `toFloat : int -> float`, and `round`/`floor`/`ceiling`/`truncate : float -> int`: saturating
  float-to-int as eco's `Float` already does (`design_docs/float-semantics.md`), at the target
  width.
- `toFloat32 : float -> Float32` and the reverse widening come out of a generic
  `toFloatN : float -> float2`.

When both sides of a generic conversion are unconstrained, defaulting makes it `Int → Int`
(the identity), or `Float → Float`.

## Run-time semantics

- **Integer arithmetic wraps** in two's complement at the type's width (`Word8` 255 + 1 is 0;
  `Int8` 127 + 1 is -128). This is eco's existing `Int` model applied at each width.
- **Division by zero** keeps eco's current total behaviour at every width: `x // 0 == 0`,
  `modBy 0 x == 0`, `remainderBy 0 x == 0`, and `minValue // -1` wraps (CGEN_084,
  `design_docs/elm-divergence.md`).
- **`negate` on an unsigned type** wraps (`negate (1 : Word8) == 255`).
- **`shiftRightZfBy`** fills zeros at the type's width.
- **`Float32`** follows `design_docs/float-semantics.md` exactly as `Float` does: IEEE
  comparisons, the same total order for `compare`, NaN-propagating `min`/`max`.
- **`==` across widths** is a type error without automatic widening, and compares at the join
  with it (03).
