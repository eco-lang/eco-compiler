// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// A hash-slotted construct (HEAP_090) and its Hashed view (HEAP_091, CGEN_097): `eco.construct.custom` with
// `hash_slot` allocates the slot after the fields and extension kind words, `eco.hashed.view` stores the hash
// there and sets bit 53, and the inline reads (eco.hash and eco.hash.mix of kind "hashed", eco.hashed.value)
// take the view's hash from the slot and its value by clearing the bit, tagged or not, while a minor
// collection in between moves the objects. A wrapper made by the kernel is read as before.

module {
  llvm.func @eco_minor_gc()
  llvm.func @eco_major_gc()

  func.func @main() -> i64 {
    %i7 = arith.constant 7 : i64
    %h1 = arith.constant 12345 : i64
    %obj = eco.construct.custom(%i7) <{tag = 2 : i64, size = 1 : i64, slot_kinds = array<i8: 1>, hash_slot}> : (i64) -> !eco.value
    %v = eco.hashed.view %obj, %h1 : !eco.value, i64 -> !eco.value

    // A tagged word (a tagged union's constructor of index 3) keeps its tag under the view bit.
    %i9 = arith.constant 9 : i64
    %h2 = arith.constant 4000000000 : i64
    %obj2 = eco.construct.custom(%i9) <{tag = 3 : i64, size = 1 : i64, slot_kinds = array<i8: 1>, hash_slot}> : (i64) -> !eco.value
    %tagged = eco.tag_word %obj2 [3] : !eco.value -> !eco.value
    %v2 = eco.hashed.view %tagged, %h2 : !eco.value, i64 -> !eco.value

    // 26 unboxed fields: K = 1 extension kind word before the slot.
    %w0 = arith.constant 100 : i64
    %w1 = arith.constant 101 : i64
    %w2 = arith.constant 102 : i64
    %w3 = arith.constant 103 : i64
    %w4 = arith.constant 104 : i64
    %w5 = arith.constant 105 : i64
    %w6 = arith.constant 106 : i64
    %w7 = arith.constant 107 : i64
    %w8 = arith.constant 108 : i64
    %w9 = arith.constant 109 : i64
    %w10 = arith.constant 110 : i64
    %w11 = arith.constant 111 : i64
    %w12 = arith.constant 112 : i64
    %w13 = arith.constant 113 : i64
    %w14 = arith.constant 114 : i64
    %w15 = arith.constant 115 : i64
    %w16 = arith.constant 116 : i64
    %w17 = arith.constant 117 : i64
    %w18 = arith.constant 118 : i64
    %w19 = arith.constant 119 : i64
    %w20 = arith.constant 120 : i64
    %w21 = arith.constant 121 : i64
    %w22 = arith.constant 122 : i64
    %w23 = arith.constant 123 : i64
    %w24 = arith.constant 124 : i64
    %w25 = arith.constant 125 : i64
    %h3 = arith.constant 777 : i64
    %wide = eco.construct.custom(%w0, %w1, %w2, %w3, %w4, %w5, %w6, %w7, %w8, %w9, %w10, %w11, %w12, %w13, %w14, %w15, %w16, %w17, %w18, %w19, %w20, %w21, %w22, %w23, %w24, %w25) <{tag = 0 : i64, size = 26 : i64, slot_kinds = array<i8: 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1>, hash_slot}> : (i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64) -> !eco.value
    %v3 = eco.hashed.view %wide, %h3 : !eco.value, i64 -> !eco.value

    llvm.call @eco_minor_gc() : () -> ()
    llvm.call @eco_major_gc() : () -> ()
    %r1 = eco.hash %v <{kind = "hashed"}> : !eco.value -> i64
    eco.dbg %r1 : i64
    // CHECK: 12345
    %r2 = eco.hash %v2 <{kind = "hashed"}> : !eco.value -> i64
    eco.dbg %r2 : i64
    // CHECK: 4000000000
    %r3 = eco.hash %v3 <{kind = "hashed"}> : !eco.value -> i64
    eco.dbg %r3 : i64
    // CHECK: 777

    %val = eco.hashed.value %v : !eco.value -> !eco.value
    %f = eco.project.custom %val[0] : !eco.value -> i64
    eco.dbg %f : i64
    // CHECK: 7
    %val2 = eco.hashed.value %v2 : !eco.value -> !eco.value
    %t2 = eco.word_tag %val2 : !eco.value -> i64
    eco.dbg %t2 : i64
    // CHECK: 3
    %u2 = eco.untag %val2 : !eco.value -> !eco.value
    %f2 = eco.project.custom %u2[0] : !eco.value -> i64
    eco.dbg %f2 : i64
    // CHECK: 9
    %val3 = eco.hashed.value %v3 : !eco.value -> !eco.value
    %f3 = eco.project.custom %val3[25] : !eco.value -> i64
    eco.dbg %f3 : i64
    // CHECK: 125

    // eco.hash.mix of a view: kHashed (18), then the stored hash, as for a wrapper: fmix32 of
    // mix(mix(2166136261, 18), 12345), mix(h, x) = (h ^ x) * 16777619, is 1599131614, twice.
    %s0 = arith.constant 2166136261 : i64
    %m1 = eco.hash.mix %s0, %v <{kind = "hashed"}> : !eco.value -> i64
    %m1f = eco.hash.finish %m1 : i64
    eco.dbg %m1f : i64
    // CHECK: 1599131614
    %m2 = eco.hash.mix %s0, %v <{kind = "hashed"}> : !eco.value -> i64
    %m2f = eco.hash.finish %m2 : i64
    eco.dbg %m2f : i64
    // CHECK: 1599131614

    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}
