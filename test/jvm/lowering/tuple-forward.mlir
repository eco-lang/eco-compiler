// Tuple scrutinee forwarding (P6-06, JVM_CGEN_015; EcoToJvmUncons.cpp forwardTupleProjections): a
// `case (xs, ys) of (x :: xs2, y :: ys2) -> ...` walk arrives as an eco.construct.tuple2 of the two lists
// used only by eco.project.tuple2 of it; the projections become the lists themselves and the tuple goes, so
// the scf.while cursor analysis (JVM_CGEN_012) sees both lists and walks chunk views by (node, idx). Only
// boxed tuples inside an scf.while are forwarded. The
// inputs are runtime-built [1 .. n] (eco.list.reverse twice: chunk views from 32 elements, cells below).
// Covered: a two-list walk over two chunks of different lengths, over a chunk and cells, over one list
// twice, from an empty list, a three-list walk through a tuple3 (in the before region), and the negative
// case, which keeps its tuple: one also passed to Debug (@keep, printed, an unboxed tuple outside a loop). Results are dot products
// (sum of x_k * y_k up to the shorter list), so a lost or repeated element is visible.
// test/jvm/dialect/tuple-forward.mlir checks the emitted forms.
// CHECK: [eco.dbg] 5525
// CHECK: [eco.dbg] 22140
// CHECK: [eco.dbg] 5525
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 105625
// CHECK: [eco.dbg] (1,2)
// CHECK: [eco.dbg] 3
module {
  // [1 .. n], consed from n down (cells).
  func.func private @range(%n: i64) -> !eco.value {
    %e = eco.constant Empty : !eco.value
    %r:2 = scf.while (%i = %n, %acc = %e) : (i64, !eco.value) -> (i64, !eco.value) {
      %z = arith.constant 0 : i64
      %more = arith.cmpi sgt, %i, %z : i64
      scf.condition(%more) %i, %acc : i64, !eco.value
    } do {
    ^bb0(%i: i64, %acc: !eco.value):
      %c = "eco.construct.list"(%i, %acc) {head_kind = 1 : i64, head_unboxed = true} : (i64, !eco.value) -> !eco.value
      %one = arith.constant 1 : i64
      %i2 = arith.subi %i, %one : i64
      scf.yield %i2, %c : i64, !eco.value
    }
    eco.return %r#1 : !eco.value
  }

  // A runtime-built [1 .. n]: reversed twice by eco.runtime.ListOps (a chunk producer).
  func.func private @built(%n: i64) -> !eco.value {
    %l = "eco.call"(%n) <{callee = @range}> : (i64) -> !eco.value
    %r1 = "eco.list.reverse"(%l) {kind = 1 : i64} : (!eco.value) -> !eco.value
    %r2 = "eco.list.reverse"(%r1) {kind = 1 : i64} : (!eco.value) -> !eco.value
    eco.return %r2 : !eco.value
  }

  // dot xs ys acc = case (xs, ys) of (x :: xs2, y :: ys2) -> dot xs2 ys2 (acc + x * y); _ -> acc
  // in the compiler's walk shape (TailRec.elm: params, a done flag, a result slot).
  func.func private @dot(%xs0: !eco.value, %ys0: !eco.value) -> i64 {
    %false = arith.constant false
    %z = arith.constant 0 : i64
    %r:5 = scf.while (%xs = %xs0, %ys = %ys0, %acc = %z, %done = %false, %res = %z) : (!eco.value, !eco.value, i64, i1, i64) -> (!eco.value, !eco.value, i64, i1, i64) {
      %true = arith.constant true
      %go = arith.xori %done, %true : i1
      scf.condition(%go) %xs, %ys, %acc, %done, %res : !eco.value, !eco.value, i64, i1, i64
    } do {
    ^bb0(%xs: !eco.value, %ys: !eco.value, %acc: i64, %done: i1, %res: i64):
      %t = eco.construct.tuple2 %xs, %ys : !eco.value, !eco.value -> !eco.value
      %a = eco.project.tuple2 %t[0] : !eco.value -> !eco.value
      %ta = eco.get_tag %a : !eco.value -> i32
      %c1 = arith.constant 1 : i32
      %ca = arith.cmpi eq, %ta, %c1 : i32
      %o:5 = eco.case %ca : i1 [1, 0] -> (!eco.value, !eco.value, i64, i1, i64) {case_kind = "bool"} {
        %b = eco.project.tuple2 %t[1] : !eco.value -> !eco.value
        %tb = eco.get_tag %b : !eco.value -> i32
        %c1b = arith.constant 1 : i32
        %cb = arith.cmpi eq, %tb, %c1b : i32
        %p:5 = eco.case %cb : i1 [1, 0] -> (!eco.value, !eco.value, i64, i1, i64) {case_kind = "bool"} {
          %a2 = eco.project.tuple2 %t[0] : !eco.value -> !eco.value
          %x = eco.project.list_head %a2 : !eco.value -> i64
          %xs2 = eco.project.list_tail %a2 : !eco.value -> !eco.value
          %b2 = eco.project.tuple2 %t[1] : !eco.value -> !eco.value
          %y = eco.project.list_head %b2 : !eco.value -> i64
          %ys2 = eco.project.list_tail %b2 : !eco.value -> !eco.value
          %m = eco.int.mul %x, %y : i64
          %acc2 = eco.int.add %acc, %m : i64
          %f = arith.constant false
          eco.yield %xs2, %ys2, %acc2, %f, %res : !eco.value, !eco.value, i64, i1, i64
        }, {
          %tr = arith.constant true
          eco.yield %xs, %ys, %acc, %tr, %acc : !eco.value, !eco.value, i64, i1, i64
        }
        eco.yield %p#0, %p#1, %p#2, %p#3, %p#4 : !eco.value, !eco.value, i64, i1, i64
      }, {
        %tr = arith.constant true
        eco.yield %xs, %ys, %acc, %tr, %acc : !eco.value, !eco.value, i64, i1, i64
      }
      scf.yield %o#0, %o#1, %o#2, %o#3, %o#4 : !eco.value, !eco.value, i64, i1, i64
    }
    eco.return %r#4 : i64
  }

  // dot3 xs ys zs: case (xs, ys, zs) of (x :: a, y :: b, z :: c) -> sum of x * y * z (a tuple3).
  func.func private @dot3(%xs0: !eco.value, %ys0: !eco.value, %zs0: !eco.value) -> i64 {
    %z = arith.constant 0 : i64
    %r:4 = scf.while (%xs = %xs0, %ys = %ys0, %zs = %zs0, %acc = %z) : (!eco.value, !eco.value, !eco.value, i64) -> (!eco.value, !eco.value, !eco.value, i64) {
      %t = eco.construct.tuple3 %xs, %ys, %zs : !eco.value, !eco.value, !eco.value -> !eco.value
      %a = eco.project.tuple3 %t[0] : !eco.value -> !eco.value
      %b = eco.project.tuple3 %t[1] : !eco.value -> !eco.value
      %c = eco.project.tuple3 %t[2] : !eco.value -> !eco.value
      %ta = eco.get_tag %a : !eco.value -> i32
      %tb = eco.get_tag %b : !eco.value -> i32
      %tc = eco.get_tag %c : !eco.value -> i32
      %nil = arith.constant 65533 : i32
      %na = arith.cmpi ne, %ta, %nil : i32
      %nb = arith.cmpi ne, %tb, %nil : i32
      %nc = arith.cmpi ne, %tc, %nil : i32
      %ab = arith.andi %na, %nb : i1
      %all = arith.andi %ab, %nc : i1
      scf.condition(%all) %xs, %ys, %zs, %acc : !eco.value, !eco.value, !eco.value, i64
    } do {
    ^bb0(%xs: !eco.value, %ys: !eco.value, %zs: !eco.value, %acc: i64):
      %x = eco.project.list_head %xs : !eco.value -> i64
      %y = eco.project.list_head %ys : !eco.value -> i64
      %w = eco.project.list_head %zs : !eco.value -> i64
      %xs2 = eco.project.list_tail %xs : !eco.value -> !eco.value
      %ys2 = eco.project.list_tail %ys : !eco.value -> !eco.value
      %zs2 = eco.project.list_tail %zs : !eco.value -> !eco.value
      %m = eco.int.mul %x, %y : i64
      %m2 = eco.int.mul %m, %w : i64
      %acc2 = eco.int.add %acc, %m2 : i64
      scf.yield %xs2, %ys2, %zs2, %acc2 : !eco.value, !eco.value, !eco.value, i64
    }
    eco.return %r#3 : i64
  }

  // Not forwarded: the tuple is also printed.
  func.func private @keep(%a: i64, %b: i64) -> i64 {
    %t = eco.construct.tuple2 %a, %b <unboxed_bitmap = 5> : i64, i64 -> !eco.value
    eco.dbg %t : !eco.value
    %x = eco.project.tuple2 %t[0] <layout = [1, 1]> : !eco.value -> i64
    %y = eco.project.tuple2 %t[1] <layout = [1, 1]> : !eco.value -> i64
    %s = eco.int.add %x, %y : i64
    eco.return %s : i64
  }

  func.func @main() -> i64 {
    %c40 = arith.constant 40 : i64
    %c35 = arith.constant 35 : i64
    %c25 = arith.constant 25 : i64
    %c0 = arith.constant 0 : i64
    %xs = "eco.call"(%c40) <{callee = @built}> : (i64) -> !eco.value
    %ys = "eco.call"(%c25) <{callee = @built}> : (i64) -> !eco.value
    %ws = "eco.call"(%c35) <{callee = @built}> : (i64) -> !eco.value
    %es = "eco.call"(%c0) <{callee = @built}> : (i64) -> !eco.value
    // xs (40) and ws (35) are chunks, ys (25) cells: a chunk and cells, a chunk with itself, cells and a chunk.
    %d1 = "eco.call"(%xs, %ys) <{callee = @dot}> : (!eco.value, !eco.value) -> i64
    eco.dbg %d1 : i64
    %d2 = "eco.call"(%xs, %xs) <{callee = @dot}> : (!eco.value, !eco.value) -> i64
    eco.dbg %d2 : i64
    %d3 = "eco.call"(%ys, %ws) <{callee = @dot}> : (!eco.value, !eco.value) -> i64
    eco.dbg %d3 : i64
    %d4 = "eco.call"(%es, %xs) <{callee = @dot}> : (!eco.value, !eco.value) -> i64
    eco.dbg %d4 : i64
    %d5 = "eco.call"(%ws, %xs, %ys) <{callee = @dot3}> : (!eco.value, !eco.value, !eco.value) -> i64
    eco.dbg %d5 : i64
    %c1 = arith.constant 1 : i64
    %c2 = arith.constant 2 : i64
    %k = "eco.call"(%c1, %c2) <{callee = @keep}> : (i64, i64) -> i64
    eco.dbg %k : i64
    eco.return %c0 : i64
  }
}
