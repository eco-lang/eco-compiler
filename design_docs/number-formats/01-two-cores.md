# 01: Two cores in one program

## The model

A project chooses its core by its project file:

- **`elm.json`**: built on **elm/core**. Existing applications and every published package.
  Type-checked with Elm's rules (`number`, `comparable`, `appendable`, `compappend` only) and
  compiled as today.
- **`eco.json`**: built on **eco/core**. Gets the new numeric types, the `int`/`float` classes and,
  optionally, automatic widening (03).

Both cores can be present in one program. elm/core is namespaced behind the scenes, so its
modules (`Basics`, `List`, …) and eco/core's do not collide, and both can be linked together.

## Types are shared, functions are namespaced

Namespacing the functions is easy. The types are the real constraint: an eco.json application that
uses elm/json gets `Json.Decode.maybe : Decoder a -> Decoder (Maybe a)` returning **elm/core's**
`Maybe`. If eco/core had its own `Maybe`, every value crossing the boundary would need converting,
and the same holds for `List`, `Result`, `String`, `Char`, `Dict`, `Set`, `Array`, `Cmd`, `Sub`,
`Task`, `Platform.Program` (which elm/browser builds on) and the rest.

**Rule T1.** Every type constructor that both cores define is one type: the type checker
identifies `eco/core:Maybe.Maybe` with `elm/core:Maybe.Maybe`, and so on. Each core has its own
copy of the functions (`List.map`, `String.length`, …), typed by its own rules.

**Rule T2.** There is one runtime: one platform, one effect-manager system, one set of ports.
Kernel code for the two cores is namespaced in C++ as the Elm functions are.

A consequence: modules in each core that mention `Int` or `Float` (`List.length`,
`String.fromInt`, `Char.toCode`, `Bitwise`) are separate functions with possibly different types
(eco/core's `String.fromInt : int -> String`), but both sides agree on the containers they pass.

## The per-application `Int` and `Float` mapping

elm/core's `Int` and `Float` must map to something concrete. The mapping is chosen per
application, not per package:

**Rule T3 (eco.json application).** elm/core's `Int` *is* eco's `Int` (64-bit), and its `Float`
*is* eco's `Float` (64-bit IEEE). They are identified like the containers, so calls between the
cores never convert. Elm packages run with eco's current native semantics.

**Rule T4 (elm.json application).** Nothing from eco/core is present, so the mapping can be
chosen freely. By default it is eco's current semantics. An optional **JS-exact mode** maps `Int`
to Elm's JavaScript behaviour so that a native build reproduces Elm on node exactly:

- `Int` is a double; `+ - *` are float operations (large values lose precision, they do not wrap);
- `//` truncates through `|0` to 32 bits; `Bitwise` works on 32 bits; `modBy 0` crashes;
- `String.fromFloat` and friends print as JavaScript does.

Elm's JS `Int` is therefore not "a 53-bit integer": it is a double with a few 32-bit operations.
Because a JS-exact build contains only Elm code, no boundary needs converting, which is why this is
a build mode rather than a separate `elm_Int` type. A separate type would split the ecosystem:
every `Decode.int`, `List.length` and `Array.get` result would need converting on the eco side.
Its main use is differential testing against node, alongside the existing parity tooling
(`test/eco-divergence/`, `-- ELM:` lines, see `design_docs/elm-divergence.md`).

## Calling elm/core's polymorphic functions at eco types

eco code may call an elm package's `number`- or `comparable`-polymorphic function at a new type,
for example `List.sum : List number -> number` at `List Int16`.

**Rule T5.** This is allowed. Under Elm's rules a function polymorphic in `number` can only use
`number` operations on that variable (`+ - * ^ negate abs compare` and integer literals), so
instantiating it at any eco number type is sound by parametricity. The monomorphizer specializes
it like any other function.

The one wrinkle is literals. `List.sum`'s `0` fits every type, but an elm package with a `1000`
literal, instantiated at `Int8`, fails the range check after monomorphization (02, "Literals").
The error has to point at the **eco call site** that chose the type, not deep inside a package
the user cannot change.

## Cost: duplicated code

A program using both cores can carry two copies of `List.map`, `Dict.insert` and so on. After
monomorphization most specializations of the two copies produce identical MLIR; merging
specializations by content would recover most of the duplication. This is an optimization, not a
correctness requirement.

## Compiler impact

The compiler hard-codes elm/core: about 31 references to `Pkg.core` and 43 to
`ModuleName.basics`, and `Basics.Int`/`Basics.Float` are recognised by name
(`Compiler.Type.Unify.isNumber`). Each needs to accept either core, and the identification of
T1/T3 needs a canonical-name mapping applied before unification. Kernel overrides, which eco
already uses for its JS kernels, are the existing precedent for resolving one package's kernel to
another implementation.
