// eco.hash.mix chains (the typed hash of a tuple or record, JVM phase 5 H10; EcoToJvmHash.cpp), each
// printed beside the walker's hash of the same value (eco.hash kind value), which it must equal
// (CGEN_095): an (Int, String) pair, a (Float -0.0, Char, Bool) triple (the Bool as i1), and a record
// of a Bool word, the empty String and a Hashed (the stored hash, not a walk of the value). Every
// number is native's: `ecoc -emit=jit` of this file (2026-12-13).
// CHECK: [eco.dbg] 1133190487
// CHECK: [eco.dbg] 1133190487
// CHECK: [eco.dbg] 1711189852
// CHECK: [eco.dbg] 1711189852
// CHECK: [eco.dbg] 3273191634
// CHECK: [eco.dbg] 3273191634
// CHECK: [eco.dbg] 257542959
// CHECK: [eco.dbg] 1741852376
// CHECK: [eco.dbg] 311195553
// CHECK: [eco.dbg] 311195553
// CHECK: [eco.dbg] 92598572
// CHECK: [eco.dbg] 92598572
module {
  func.func @main() -> i64 {
    %off = arith.constant 2166136261 : i64
    %c256 = arith.constant 256 : i64
    %i = arith.constant 7 : i64
    %s = eco.string_literal "ab" : !eco.value
    %m1 = eco.hash.mix %off, %off <{kind = "marker", marker = 7 : i64}> : i64 -> i64
    %m2 = eco.hash.mix %m1, %i <{kind = "int"}> : i64 -> i64
    %m3 = eco.hash.mix %m2, %s <{kind = "string"}> : !eco.value -> i64
    %h1 = eco.hash.finish %m3 : i64
    %bi = eco.box %i : i64 -> !eco.value
    %t1 = "eco.construct.tuple2"(%bi, %s) {unboxed_bitmap = 0 : i64} : (!eco.value, !eco.value) -> !eco.value
    %w1 = eco.hash %t1 <{kind = "value"}> : !eco.value -> i64
    %f = arith.constant -0.0 : f64
    %c = arith.constant 120 : i32
    %b = arith.constant true
    %n1 = eco.hash.mix %off, %off <{kind = "marker", marker = 7 : i64}> : i64 -> i64
    %n2 = eco.hash.mix %n1, %f <{kind = "float"}> : f64 -> i64
    %n3 = eco.hash.mix %n2, %c <{kind = "char"}> : i32 -> i64
    %n4 = eco.hash.mix %n3, %b <{kind = "bool"}> : i1 -> i64
    %h2 = eco.hash.finish %n4 : i64
    %bf = eco.box %f : f64 -> !eco.value
    %bc = eco.box %c : i32 -> !eco.value
    %bb = eco.constant True : !eco.value
    %t2 = "eco.construct.tuple3"(%bf, %bc, %bb) {unboxed_bitmap = 0 : i64} : (!eco.value, !eco.value, !eco.value) -> !eco.value
    %w2 = eco.hash %t2 <{kind = "value"}> : !eco.value -> i64
    %fw = eco.constant False : !eco.value
    %e = eco.constant Empty : !eco.value
    %k = arith.constant -12 : i64
    %hobj = "eco.construct.custom"(%k) {tag = 1 : i64, size = 1 : i64, slot_kinds = array<i8: 1>, hash_slot} : (i64) -> !eco.value
    %z0 = arith.constant 0 : i64
    %hd = eco.hashed.view %hobj, %z0 : !eco.value, i64 -> !eco.value
    %r1 = eco.hash.mix %off, %off <{kind = "marker", marker = 11 : i64}> : i64 -> i64
    %r2 = eco.hash.mix %r1, %fw <{kind = "boolword"}> : !eco.value -> i64
    %r3 = eco.hash.mix %r2, %e <{kind = "string"}> : !eco.value -> i64
    %r4 = eco.hash.mix %r3, %hd <{kind = "hashed"}> : !eco.value -> i64
    %h3 = eco.hash.finish %r4 : i64
    %rec = "eco.construct.record"(%fw, %e, %hd) {field_count = 3 : i64, slot_kinds = array<i8: 0, 0, 0>} : (!eco.value, !eco.value, !eco.value) -> !eco.value
    %w3 = eco.hash %rec <{kind = "value"}> : !eco.value -> i64
    %hh = eco.hash %hd <{kind = "hashed"}> : !eco.value -> i64
    %hi = eco.hash %k <{kind = "int"}> : i64 -> i64
    %hb = eco.hash %b <{kind = "bool"}> : i1 -> i64
    %hbw = eco.hash %bb <{kind = "value"}> : !eco.value -> i64
    %hs = eco.hash %e <{kind = "string"}> : !eco.value -> i64
    %he = eco.hash %e <{kind = "value"}> : !eco.value -> i64
    eco.dbg %h1, %w1, %h2, %w2, %h3, %w3 : i64, i64, i64, i64, i64, i64
    eco.dbg %hh, %hi, %hb, %hbw, %hs, %he : i64, i64, i64, i64, i64, i64
    %z = arith.constant 0 : i64
    return %z : i64
  }
}
