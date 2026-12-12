# JVM elm/core kernel

`src/eco/kernel/elm/`: the Java elm/core kernel (and the `VirtualDom.text` stub), one class per
kernel module, `Elm_Kernel_<Module>_<name>` -> `eco.kernel.elm.<Module>.<name>`. Owner:
[sub-plan 06](../../plans/jvm-backend-06-kernel.md). Built into `build/jvm/eco-runtime.jar`
with the runtime by `cmake --build build --target jvm-runtime`.
