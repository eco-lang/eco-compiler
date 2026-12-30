// The type-table payload of a program written with type descriptors equals that of the same program written with
// the hand-written table they must give (CGEN_114, JVM_DBG_001): eco-jvmc rebuilds the table from the descriptors
// (eco::lowerTypeDescsToTable) before the payload is written, so the `ecotypetable 1` text the main class hands to
// TypeTable.register is byte-identical. The programs are test/jvm/lowering/type-desc-payload{,-table}.mlir, which
// the lowering suite also runs (same output).
//
// RUN: %eco-jvmc %S/../lowering/type-desc-payload.mlir --emit=jvm-mlir -o %t/desc.mlir
// RUN: %eco-jvmc %S/../lowering/type-desc-payload-table.mlir --emit=jvm-mlir -o %t/table.mlir
// RUN: grep ecotypetable %t/desc.mlir > %t/desc.payload && grep ecotypetable %t/table.mlir > %t/table.payload
// RUN: test -s %t/desc.payload && cmp %t/desc.payload %t/table.payload
// RUN: cat %t/desc.payload | %FileCheck %s
//
// (The payload's newlines print as \0A.)
// CHECK: ecotypetable 1\0Atypes 13\0A0 0 0\0A1 0 1\0A2 0 4\0A3 1 0\0A4 4 0 2\0A5 8 0 6 7 0 3 0\0A
// CHECK-SAME: strings 18\0ALeaf\0ANode\0Afield0\0Afield1\0Afield2\0AMain.Tree\0ANothing\0AJust\0AMaybe.Maybe\0A
