// eco.hash (hand-written fixtures only; JVM profile hashIntrinsic=false): every kind gives the native
// numbers (EcoToLLVMArith.cpp HashOpLowering; the Java walker is eco.kernel.eco.ValueHash).
// Expected output: native `ecoc -emit=jit` (2026-12-12), its banner lines aside.
// CHECK: [eco.dbg] 263071662
// CHECK: [eco.dbg] 593676089
// CHECK: [eco.dbg] 2277228005
// CHECK: [eco.dbg] 311195553
// CHECK: [eco.dbg] 1195040491
// CHECK: [eco.dbg] 2442108173
module {
  func.func @main() -> i64 {
    %i = arith.constant 7 : i64
    %f = arith.constant 1.5 : f64
    %c = arith.constant 97 : i32
    %b = arith.constant true
    %s = eco.string_literal "ab" : !eco.value
    %h1 = eco.hash %i <{kind = "int"}> : i64 -> i64
    %h2 = eco.hash %f <{kind = "float"}> : f64 -> i64
    %h3 = eco.hash %c <{kind = "char"}> : i32 -> i64
    %h4 = eco.hash %b <{kind = "bool"}> : i1 -> i64
    %h5 = eco.hash %s <{kind = "string"}> : !eco.value -> i64
    %bi = eco.box %i : i64 -> !eco.value
    %t = eco.construct.custom(%bi, %s) <{slot_kinds = array<i8: 0, 0>, tag = 2 : i64, size = 2 : i64}> : (!eco.value, !eco.value) -> !eco.value
    %h6 = eco.hash %t <{kind = "value"}> : !eco.value -> i64
    eco.dbg %h1, %h2, %h3, %h4, %h5, %h6 : i64, i64, i64, i64, i64, i64
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
