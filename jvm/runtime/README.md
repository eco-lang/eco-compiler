# JVM runtime core

`src/eco/runtime/`: values, closures, apply, equality, compare, the typed debug printer and the
program entry of the JVM backend. Owner: [sub-plan 03](../../plans/jvm-backend-03-runtime.md).
Built into `build/jvm/eco-runtime.jar` by `cmake --build build --target jvm-runtime`.
