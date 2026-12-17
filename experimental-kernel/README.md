# eco/experimental

Experimental APIs for eco programs: values of any type as one type, JSON for any type, and n-dimensional
numeric arrays.

`eco/experimental` holds APIs whose design is not settled. `Dynamic` and `Json.Auto` moved here from
`eco/system` unchanged (plans/eco-experimental-package.md in the eco repository) while their security
and safety are considered: they can see inside, and `Json.Auto.decoder` can build, values of types
whose modules keep their constructors private, and functions cannot yet be recovered from a
`Dynamic`. Expect these modules to change.

> **Status:** `Dynamic` and `Json.Auto` are native only. Under JavaScript the modules compile and run, but `Dynamic.isSupported` is
> `False`, `Dynamic.to` returns `Err NotSupported`, every type is opaque, `Json.Auto.encode` gives one
> placeholder object and `Json.Auto.decoder` always fails.

## Modules

- `Dynamic` (native only): a value of any type as one type, `Dynamic`, recovered with
  a type check (`Dynamic.from`, `Dynamic.to`), taken apart one level at a time (`inspect`, `field`,
  `ctorName`, `elements`) and printed (`toString`); and types as values (`Dynamic.witness`,
  `describe`, `typeName`). It reads the type table the compiler emits for `Debug.toString`
  (plans/dynamic.md in the eco repository): the compiler passes each `from` and `witness` its type's
  id, and rejects a witness of a type with a function in it. `src/eco-experimental/Dynamic/`, and
  `src/Eco/Kernel/Dynamic.js` (stubs) in JavaScript.
- `Json.Auto` (native only): JSON for any type without a hand-written encoder or decoder:
  `Json.Auto.encode` gives any value as a `Json.Encode.Value` and `Json.Auto.decoder` decodes one at the
  type it is used at, by one mapping (records as objects, custom types as `{"tag":..,"contents":..}`,
  Maybe as `null` or the value, ...; the module's documentation has it). An encoded array or object is a
  view of the value, made in O(1), and decodes back at its own type in O(1); `==` on Values compares JSON.
  Built on `Dynamic` (plans/json-value-native-representation.md in the eco repository):
  `src/eco-experimental/JsonAuto/`, over the runtime's `allocator/JsonMapping.hpp`, and
  `src/Eco/Kernel/JsonAuto.js` (stubs) in JavaScript.
- `Tensor` (native, JVM and JavaScript): an immutable n-dimensional array (rank 0 to 8, at most
  2147483639 elements) of one element type, `F64`, `F32`, `I64`, `I32`, `U8` or `Boolean`, stored flat
  and row-major: constructors, shape operations, element-wise arithmetic with numpy broadcasting,
  reductions, `matmul`, `dot`, `outer`, a Gauss-Jordan `inverse`, and `toBytes`/`fromBytes`. `==`
  compares element type, shape and elements; `Debug.toString` prints `<tensor F64 [2,2] [1,2,3,4]>`.
  Every Float written into a tensor goes through one conversion table, the same on all three backends
  (NaN and the infinities become 0 in the integer types; I32 and U8 wrap as JavaScript's typed arrays
  do; I64 clamps). No BLAS and no fused multiply-add: results are bit-identical across backends.
  `src/Tensor.elm`, `src/eco-experimental/Tensor/` (the operations in the header-only `TensorOps.hpp`),
  `jvm/src/eco/kernel/experimental/Tensor.java` and `src/Eco/Kernel/Tensor.js`
  (plans/eco-0.3.0-elm-explorations-04-tensor-experimental-api.md in the eco repository).
- `Tensor.Math`: zero-copy views between `elm-explorations/linear-algebra`'s `Vec2`, `Vec3`, `Vec4` and
  `Mat4` and `F64` tensors (a `Mat4` is its 4x4 tensor stored column by column, so the tensor is the
  matrix's transpose).

### Tensor errors

What depends on a shape or a list's length returns `Maybe`: `fromList` with a wrong element count or
an invalid shape, `reshape` to another count, `slice` out of range, `concat` of mismatched shapes or
element types, `get` out of range, `max` and `argmax` of an empty tensor, `inverse` of a singular,
non-square or integer tensor, `fromBytes` of the wrong width. Arithmetic on operands that cannot be
combined ends the program with a message naming the operation and both operands, as a failed pattern
match would: element-wise operations on shapes that do not broadcast
(`Tensor.add: shapes [2,3] and [4] do not broadcast`) or on different element types, `matmul`, `dot`
and `outer` on shapes that do not fit, arithmetic, `sum` or `mean` on `Boolean` tensors, and any result
of more than 2147483639 elements.

### Tensor limits and divergences

- **I64 on JavaScript:** an `I64` element is a `BigInt` there and is stored exactly, but an Elm `Int`
  is a double, so `fromIntList`, `toIntList` and `get` are exact only up to 2^53 in magnitude.
  Natively and on the JVM they are exact over the whole 64-bit range.
- **Bytes:** `toBytes` of a tensor larger than the largest `Bytes` value ends the program: 4 GiB
  natively, 2147483639 bytes on the JVM (a `byte[]`); node 22's `ArrayBuffer` allows more.
- `Tensor` is opaque to `Json.Auto` (it writes `{"$eco":"Json.Auto cannot encode Tensor.Tensor"}`) and to
  ports (a port payload holding a tensor is a compile error natively).

## Using it

Add `"eco/experimental": "1.0.0"` to an application's dependencies, with its own dependencies
`elm/bytes` and `elm-explorations/linear-algebra` (direct or indirect), as for any package. The package is bundled with
eco, as `eco/system` is; in the eco repository, pass
`--local-package eco/experimental=<repo>/experimental-kernel`.

The C++ kernels build as `EcoExperimental_<Module>` static libraries (`CMakeLists.txt`), linked into
every program like eco/system's. They use eco/system's helper header (`eco-system/Core/Core.hpp`) and
link `EcoSystem_Core`.
