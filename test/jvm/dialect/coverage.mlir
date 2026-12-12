// Every jvm op has an emitter test: each op the dialect registers appears in at least one of the
// fixtures below, all of which emit their classes and run them under -Xverify:all (an op with no
// encoding would fail there). The instruction table must also agree with CodeBuilder's own operand
// table, opcode by opcode (jvm-dialect-tool --check-insn-table builds each table op's CodeBuilder
// call with operands of the row's kinds and checks the stack effect and the opcode written).
//
// RUN: %tool --list-ops > %t/ops.txt && test "$(wc -l < %t/ops.txt)" -ge 100
// RUN: cat %S/arith.mlir %S/constants.mlir %S/locals.mlir %S/control.mlir %S/objects.mlir %S/branch-relaxation.mlir %S/ldc-wide.mlir > %t/emitted.mlir
// RUN: for op in $(cat %t/ops.txt); do grep -qE "(^|[ =])$(echo $op | sed 's/\./[.]/')( |$)" %t/emitted.mlir || { echo "no emitter test for $op"; exit 1; }; done
// RUN: %tool --check-insn-table | %FileCheck %s
//
// CHECK: insn-table: 74 table ops, 74 CodeBuilder Ops: agree
