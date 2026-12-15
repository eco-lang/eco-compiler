// Typed shapes (design_docs/jvm-backend/values-and-shapes.md §2, plans/jvm-phase3-08-shape-lowering.md): a record
// R:JDCO, a constructor C:JDC, pairs T2:JD, triples T3:DCO and lists of Char and Float, built from
// primitives and projected through their `layout` (JVM_CGEN_009) back to primitives, with no boxing
// at any typed site (test/jvm/dialect/shapes.mlir counts the Rt.box*/unbox* calls). The record and
// the constructor are instances of the generated classes eco/program/shapes/RecordJDCO and
// CustomJDC; the kernel side (Rt.record through Shapes, here the printer reading them back) sees the
// same values. Printed untyped.
// CHECK: [eco.dbg] { f0 = 4, f1 = 1.5, f2 = 'x', f3 = "s" }
// CHECK: [eco.dbg] Ctor1 4 0.5 'x'
// CHECK: [eco.dbg] { f0 = 4 }
// CHECK: [eco.dbg] [0.5]
// CHECK: [eco.dbg] ['x']
// CHECK: [eco.dbg] ['y']
// CHECK: [eco.dbg] ['y','x']
// CHECK: [eco.dbg] [0.5]
// CHECK: [eco.dbg] { f0 = 7, f1 = 1.5, f2 = 'y', f3 = ['y','x'] }
"builtin.module"() ({
  "func.func"() <{function_type = () -> (!eco.value), sym_name = "main", sym_visibility = "private"}> ({
    %i = "arith.constant"() <{value = 3 : i64}> : () -> i64
    %one = "arith.constant"() <{value = 1 : i64}> : () -> i64
    %f = "arith.constant"() <{value = 0.5 : f64}> : () -> f64
    %c = "arith.constant"() <{value = 120 : i32}> : () -> i32
    %c2 = "arith.constant"() <{value = 121 : i32}> : () -> i32
    %s = "eco.string_literal"() {value = "s"} : () -> !eco.value
    %nil = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    // Record R:JDCO: construct, project every slot, rebuild.
    %r = "eco.construct.record"(%i, %f, %c, %s) {field_count = 4 : i64, slot_kinds = array<i8: 1, 2, 3, 0>} : (i64, f64, i32, !eco.value) -> !eco.value
    %ri = "eco.project.record"(%r) {field_index = 0 : i64, layout = array<i8: 1, 2, 3, 0>} : (!eco.value) -> i64
    %rf = "eco.project.record"(%r) {field_index = 1 : i64, layout = array<i8: 1, 2, 3, 0>} : (!eco.value) -> f64
    %rc = "eco.project.record"(%r) {field_index = 2 : i64, layout = array<i8: 1, 2, 3, 0>} : (!eco.value) -> i32
    %rs = "eco.project.record"(%r) {field_index = 3 : i64, layout = array<i8: 1, 2, 3, 0>} : (!eco.value) -> !eco.value
    %i2 = "eco.int.add"(%ri, %one) : (i64, i64) -> i64
    %f2 = "eco.float.add"(%rf, %f) : (f64, f64) -> f64
    %f3 = "eco.float.add"(%f2, %f) : (f64, f64) -> f64
    %r2 = "eco.construct.record"(%i2, %f3, %rc, %rs) {field_count = 4 : i64, slot_kinds = array<i8: 1, 2, 3, 0>} : (i64, f64, i32, !eco.value) -> !eco.value
    "eco.dbg"(%r2) : (!eco.value) -> ()
    // Constructor C:JDC (tag 1).
    %k = "eco.construct.custom"(%i2, %f, %c) {constructor = "K", size = 3 : i64, slot_kinds = array<i8: 1, 2, 3>, tag = 1 : i64} : (i64, f64, i32) -> !eco.value
    "eco.dbg"(%k) : (!eco.value) -> ()
    %k0 = "eco.project.custom"(%k) {field_index = 0 : i64, layout = array<i8: 1, 2, 3>} : (!eco.value) -> i64
    %k1 = "eco.project.custom"(%k) {field_index = 1 : i64, layout = array<i8: 1, 2, 3>} : (!eco.value) -> f64
    %k2 = "eco.project.custom"(%k) {field_index = 2 : i64, layout = array<i8: 1, 2, 3>} : (!eco.value) -> i32
    // Pair T2:JD and triple T3:DCO.
    %t = "eco.construct.tuple2"(%k0, %k1) {unboxed_bitmap = 9 : i64} : (i64, f64) -> !eco.value
    %t0 = "eco.project.tuple2"(%t) {field = 0 : i64, layout = array<i8: 1, 2>} : (!eco.value) -> i64
    %t1 = "eco.project.tuple2"(%t) {field = 1 : i64, layout = array<i8: 1, 2>} : (!eco.value) -> f64
    %u = "eco.construct.tuple3"(%t1, %k2, %s) {unboxed_bitmap = 14 : i64} : (f64, i32, !eco.value) -> !eco.value
    %u1 = "eco.project.tuple3"(%u) {field = 1 : i64, layout = array<i8: 2, 3, 0>} : (!eco.value) -> i32
    // Lists of Char and of Float.
    %l1 = "eco.construct.list"(%u1, %nil) {head_kind = 3 : i64, head_unboxed = true} : (i32, !eco.value) -> !eco.value
    %l2 = "eco.construct.list"(%c2, %l1) {head_kind = 3 : i64, head_unboxed = true} : (i32, !eco.value) -> !eco.value
    %h = "eco.project.list_head"(%l2) : (!eco.value) -> i32
    %lf = "eco.construct.list"(%t1, %nil) {head_kind = 2 : i64, head_unboxed = true} : (f64, !eco.value) -> !eco.value
    %hf = "eco.project.list_head"(%lf) : (!eco.value) -> f64
    %tl = "eco.project.list_tail"(%l2) : (!eco.value) -> !eco.value
    %hh = "eco.project.list_head"(%tl) : (!eco.value) -> i32
    // The primitives read back, then all of it in one record.
    %b0 = "eco.construct.custom"(%t0) {constructor = "B", size = 1 : i64, slot_kinds = array<i8: 1>, tag = 0 : i64} : (i64) -> !eco.value
    %b0v = "eco.project.custom"(%b0) {field_index = 0 : i64, layout = array<i8: 1>} : (!eco.value) -> i64
    %p0 = "eco.construct.list"(%b0v, %nil) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
    %p0h = "eco.project.list_head"(%p0) : (!eco.value) -> i64
    %e0 = "eco.construct.tuple2"(%p0h, %s) {unboxed_bitmap = 1 : i64} : (i64, !eco.value) -> !eco.value
    %e1 = "eco.construct.tuple2"(%t1, %s) {unboxed_bitmap = 2 : i64} : (f64, !eco.value) -> !eco.value
    %e2 = "eco.construct.tuple2"(%hh, %s) {unboxed_bitmap = 3 : i64} : (i32, !eco.value) -> !eco.value
    %e3 = "eco.construct.tuple2"(%h, %s) {unboxed_bitmap = 3 : i64} : (i32, !eco.value) -> !eco.value
    %x0 = "eco.project.tuple2"(%e0) {field = 0 : i64, layout = array<i8: 1, 0>} : (!eco.value) -> i64
    %x1 = "eco.project.tuple2"(%e1) {field = 0 : i64, layout = array<i8: 2, 0>} : (!eco.value) -> f64
    %x2 = "eco.project.tuple2"(%e2) {field = 0 : i64, layout = array<i8: 3, 0>} : (!eco.value) -> i32
    %x3 = "eco.project.tuple2"(%e3) {field = 0 : i64, layout = array<i8: 3, 0>} : (!eco.value) -> i32
    %w0 = "eco.construct.record"(%x0) {field_count = 1 : i64, slot_kinds = array<i8: 1>} : (i64) -> !eco.value
    "eco.dbg"(%w0) : (!eco.value) -> ()
    %w1 = "eco.construct.list"(%x1, %nil) {head_kind = 2 : i64, head_unboxed = true} : (f64, !eco.value) -> !eco.value
    "eco.dbg"(%w1) : (!eco.value) -> ()
    %w2 = "eco.construct.list"(%x2, %nil) {head_kind = 3 : i64, head_unboxed = true} : (i32, !eco.value) -> !eco.value
    "eco.dbg"(%w2) : (!eco.value) -> ()
    %w3 = "eco.construct.list"(%x3, %nil) {head_kind = 3 : i64, head_unboxed = true} : (i32, !eco.value) -> !eco.value
    "eco.dbg"(%w3) : (!eco.value) -> ()
    "eco.dbg"(%l2) : (!eco.value) -> ()
    %w4 = "eco.construct.list"(%hf, %nil) {head_kind = 2 : i64, head_unboxed = true} : (f64, !eco.value) -> !eco.value
    "eco.dbg"(%w4) : (!eco.value) -> ()
    %seven = "eco.int.add"(%b0v, %i) : (i64, i64) -> i64
    %all = "eco.construct.record"(%seven, %f3, %h, %l2) {field_count = 4 : i64, slot_kinds = array<i8: 1, 2, 3, 0>} : (i64, f64, i32, !eco.value) -> !eco.value
    "eco.dbg"(%all) : (!eco.value) -> ()
    "eco.return"(%nil) : (!eco.value) -> ()
  }) : () -> ()
}) : () -> ()
