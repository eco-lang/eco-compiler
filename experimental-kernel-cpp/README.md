# eco/experimental

Experimental APIs for eco programs: values of any type as one type, and JSON for any type.

`eco/experimental` holds APIs whose design is not settled. `Dynamic` and `Json.Auto` moved here from
`eco/system` unchanged (plans/eco-experimental-package.md in the eco repository) while their security
and safety are considered: they can see inside, and `Json.Auto.decoder` can build, values of types
whose modules keep their constructors private, and functions cannot yet be recovered from a
`Dynamic`. Expect these modules to change.

> **Status:** native only. Under JavaScript the modules compile and run, but `Dynamic.isSupported` is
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

## Using it

Add `"eco/experimental": "1.0.0"` to an application's dependencies. The package is bundled with
eco, as `eco/system` is; in the eco repository, pass
`--local-package eco/experimental=<repo>/experimental-kernel-cpp`.

The C++ kernels build as `EcoExperimental_<Module>` static libraries (`CMakeLists.txt`), linked into
every program like eco/system's. They use eco/system's helper header (`eco-system/Core/Core.hpp`) and
link `EcoSystem_Core`.
