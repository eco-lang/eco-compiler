// An Eco_Kernel_ module in no row of the binding table (JvmSymbols.cpp kernelBindingRules) is an error:
// the eco/* libraries share the prefix, so each module is listed in the row of its package.
// ERROR: eco-jvmc: kernel @Eco_Kernel_Nope_read is not available on the JVM (module Nope is in no row of the kernel binding table)
"builtin.module"() ({
  "func.func"() <{function_type = (!eco.value) -> !eco.value, sym_name = "Eco_Kernel_Nope_read", sym_visibility = "private"}> ({
  ^bb0(%arg0: !eco.value):
    %0 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    "eco.return"(%0) : (!eco.value) -> ()
  }) {is_kernel = true} : () -> ()
  "func.func"() <{function_type = () -> (!eco.value), sym_name = "main", sym_visibility = "private"}> ({
    %v1 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %v2 = "eco.call"(%v1) {callee = @Eco_Kernel_Nope_read} : (!eco.value) -> !eco.value
    "eco.return"(%v2) : (!eco.value) -> ()
  }) : () -> ()
  "eco.type_table"() {types = [[0, 0, 0], [1, 0, 1], [2, 0, 2], [3, 0, 3], [4, 0, 4], [5, 0, 5], [6, 1, 0], [7, 2, 2, 0, 2], [8, 3, 2, 2], [9, 4, 0, 3], [10, 4, 3, 2], [11, 1, 4]], fields = [[0, 0], [1, 4], [2, 0], [3, 1], [4, 0]], ctors = [[0, 5, 0, 0], [1, 6, 0, 0], [2, 7, 0, 0], [0, 8, 4, 1], [1, 9, 0, 0]], func_args = [], strings = ["field0", "field1", "x", "y", "field0", "LT", "EQ", "GT", "Just", "Nothing"]} : () -> ()
}) : () -> ()
