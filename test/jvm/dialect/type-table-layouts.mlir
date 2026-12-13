// Shape classes for the layouts the module's eco.type_table names (EcoToJvmShapes.cpp,
// collectLayoutKeys): a kernel that builds values from the table (flags, ports) finds their classes
// though no code of the program constructs or projects them, e.g. a Dict String Int's RBNode, layout
// C:OOJOO (FlagsNativeTypesTest). A field's letter is its type's: Primitive Int/Float/Char J/D/C, else O
// (a Bool too). Layouts of three slots or fewer are runtime classes; none is emitted for them.
//
// RUN: %eco-jvmc %s --emit=jvm-mlir -o - | %FileCheck %s
// RUN: %eco-jvmc %s --emit=jvm-stack-mlir -o %t/s.mlir
//
// CHECK-DAG: jvm.class @"eco/program/shapes/CustomO2JO2"
// CHECK-DAG: jvm.class @"eco/program/shapes/RecordJDCO"
// CHECK-NOT: jvm.class @"eco/program/shapes/CustomJO"
"builtin.module"() ({
  "func.func"() <{function_type = () -> (!eco.value), sym_name = "main", sym_visibility = "private"}> ({
    %u = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    "eco.return"(%u) : (!eco.value) -> ()
  }) : () -> ()
  // Types: 0 Int, 1 String, 2 Bool, 3 the tree (ctors 0..1), 4 Float, 5 Char, 6 a record (fields 5..8),
  // 7 a two-field custom (ctor 2: J O, a runtime class).
  "eco.type_table"() {types = [[0, 0, 0], [1, 0, 4], [2, 0, 3], [3, 4, 0, 2], [4, 0, 1], [5, 0, 2], [6, 3, 5, 4], [7, 4, 2, 1]], fields = [[0, 2], [1, 1], [2, 0], [3, 3], [4, 3], [5, 0], [6, 4], [7, 5], [8, 1], [9, 0], [10, 1]], ctors = [[0, 11, 0, 0], [1, 12, 0, 5], [0, 13, 9, 2]], func_args = [], strings = ["field0", "field1", "field2", "field3", "field4", "a", "b", "c", "d", "field0", "field1", "Leaf", "Node", "Pair"]} : () -> ()
}) : () -> ()
