// list-chunks.mlir lowered with an outlining budget of 2,000 bytes (P6-06, JVM_CGEN_014): @main (3,031 bytes
// with its list templates inline) is converted with every template outlined into a helper method of its class
// (471 bytes), the helpers keeping the chunk arms, and the output must be exactly list-chunks.mlir's (the
// directives and the program below are a copy of it; test/jvm/dialect/list-outline.mlir checks the form).
// LOWER-FLAGS: --arm-budget=2000
// Chunk-aware list consumers in generated code (JVM phase 6 plan 04 S3; EcoToJvmList.cpp chunk arms,
// EcoToJvmListCursor.cpp). The inputs are runtime-built lists (eco.list.reverse, the map templates'
// ListBuilder) of 40 Ints, Floats, Chars and boxed Justs: cells today, chunk views once the runtime
// producers make them (plan 04 S4), and the output must be the same either way. Covered: the template
// chunk arms (map, indexed_map, filter, filter_map, foldl, foldr, any, all, map2 over lists of different
// lengths) with their callback order; the scf.while cursor lowering of hand-written walks (Int, Float,
// Char and boxed heads; a walk with no head read; a look-ahead `x :: y :: _` tail; an eco.case dispatch
// on the list; a position escaping through a result slot, dropWhile-style, materialised after the loop,
// and through a slot holding the best position so far; a tail shared by two branches and tested;
// nested walks; per-element order of a loop's side effects); and the non-loop fallback (a non-tail
// recursion keeps Cons.tail()). Weighted sums (sum of k * x_k) make any order or position error visible.
// test/jvm/dialect/list-chunks.mlir checks the emitted forms.
// Expected output: the closed forms (sum of k^2 over [1 .. 40] = 22140, sum k (k + 3) to 37 = 19684,
// 22140 * 91, sum k (k + 64) = 74620, ...), as the cell runtime gives them (native ecoc -emit=jit does
// not run this hand-written module: the JIT faults in invokePacked, 2026-12-14).
// CHECK: [eco.dbg] 22140
// CHECK: [eco.dbg] 22140
// CHECK: [eco.dbg] 40
// CHECK: [eco.dbg] 40
// CHECK: [eco.dbg] 40
// CHECK: [eco.dbg] 820040
// CHECK: [eco.dbg] 4
// CHECK: [eco.dbg] 37
// CHECK: [eco.dbg] 19684
// CHECK: [eco.dbg] 5
// CHECK: [eco.dbg] 31
// CHECK: [eco.dbg] 10
// CHECK: [eco.dbg] 40
// CHECK: [eco.dbg] 0
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 40
// CHECK: [eco.dbg] 2
// CHECK: [eco.dbg] 4
// CHECK: [eco.dbg] 2014740
// CHECK: [eco.dbg] 22140
// CHECK: [eco.dbg] 74620
// CHECK: [eco.dbg] 22140
// CHECK: [eco.dbg] 44280
// CHECK: [eco.dbg] 5530
// CHECK: [eco.dbg] 650260
// CHECK: [eco.dbg] 6
// CHECK: [eco.dbg] -5525
// CHECK: [eco.dbg] 477699
// CHECK: [eco.dbg] 913252
// CHECK: [eco.dbg] 477699
// CHECK: [eco.dbg] 819
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 2
// CHECK: [eco.dbg] 3
// CHECK: [eco.dbg] 4
// CHECK: [eco.dbg] 5
// CHECK: [eco.dbg] 6
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 2
// CHECK: [eco.dbg] 3
// CHECK: [eco.dbg] 4
// CHECK: [eco.dbg] 5
// CHECK: [eco.dbg] 6
// CHECK: [eco.dbg] 6
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 2
// CHECK: [eco.dbg] 3
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 1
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

  // A runtime-built [1 .. n]: reversed twice by eco.runtime.ListOps (a chunk producer from plan 04 S4).
  func.func private @built(%n: i64) -> !eco.value {
    %l = "eco.call"(%n) <{callee = @range}> : (i64) -> !eco.value
    %r1 = "eco.list.reverse"(%l) {kind = 1 : i64} : (!eco.value) -> !eco.value
    %r2 = "eco.list.reverse"(%r1) {kind = 1 : i64} : (!eco.value) -> !eco.value
    eco.return %r2 : !eco.value
  }

  // sum of k * x_k over an Int list: a cursor walk (head and step in the after region).
  func.func private @wsum(%xs: !eco.value) -> i64 {
    %z = arith.constant 0 : i64
    %one = arith.constant 1 : i64
    %r:3 = scf.while (%l = %xs, %k = %one, %acc = %z) : (!eco.value, i64, i64) -> (!eco.value, i64, i64) {
      %t = eco.get_tag %l : !eco.value -> i32
      %nil = arith.constant 65533 : i32
      %isnil = arith.cmpi eq, %t, %nil : i32
      %true = arith.constant true
      %cons = arith.xori %isnil, %true : i1
      scf.condition(%cons) %l, %k, %acc : !eco.value, i64, i64
    } do {
    ^bb0(%l: !eco.value, %k: i64, %acc: i64):
      %h = eco.project.list_head %l : !eco.value -> i64
      %tl = eco.project.list_tail %l : !eco.value -> !eco.value
      %m = eco.int.mul %k, %h : i64
      %acc2 = eco.int.add %acc, %m : i64
      %k2 = eco.int.add %k, %one : i64
      scf.yield %tl, %k2, %acc2 : !eco.value, i64, i64
    }
    eco.return %r#2 : i64
  }

  // The compiler's walk shape (TailRec.elm): params, a done flag, a result slot; the list's tag tested
  // in the after region, the step through an eco.case. A walk with no head read: its steps use
  // ListChunk.run()/next().
  func.func private @lenw(%xs: !eco.value) -> i64 {
    %false = arith.constant false
    %z = arith.constant 0 : i64
    %r:4 = scf.while (%l = %xs, %n = %z, %done = %false, %res = %z) : (!eco.value, i64, i1, i64) -> (!eco.value, i64, i1, i64) {
      %true = arith.constant true
      %go = arith.xori %done, %true : i1
      scf.condition(%go) %l, %n, %done, %res : !eco.value, i64, i1, i64
    } do {
    ^bb0(%l: !eco.value, %n: i64, %done: i1, %res: i64):
      %t = eco.get_tag %l : !eco.value -> i32
      %nil = arith.constant 65533 : i32
      %isnil = arith.cmpi eq, %t, %nil : i32
      %s:4 = eco.case %isnil : i1 [1, 0] -> (!eco.value, i64, i1, i64) {case_kind = "bool"} {
        %true = arith.constant true
        eco.yield %l, %n, %true, %n : !eco.value, i64, i1, i64
      }, {
        %tl = eco.project.list_tail %l : !eco.value -> !eco.value
        %one = arith.constant 1 : i64
        %n2 = eco.int.add %n, %one : i64
        %f = arith.constant false
        %z2 = arith.constant 0 : i64
        eco.yield %tl, %n2, %f, %z2 : !eco.value, i64, i1, i64
      }
      scf.yield %s#0, %s#1, %s#2, %s#3 : !eco.value, i64, i1, i64
    }
    eco.return %r#3 : i64
  }

  // dropWhile (< k): the rest of the list leaves the loop through the result slot (an escape slot), and
  // is a list value again after the loop (a view when the walk stopped inside a chunk's run).
  func.func private @dropLt(%xs: !eco.value, %lim: i64) -> !eco.value {
    %false = arith.constant false
    %e = eco.constant Empty : !eco.value
    %r:3 = scf.while (%l = %xs, %done = %false, %res = %e) : (!eco.value, i1, !eco.value) -> (!eco.value, i1, !eco.value) {
      %true = arith.constant true
      %go = arith.xori %done, %true : i1
      scf.condition(%go) %l, %done, %res : !eco.value, i1, !eco.value
    } do {
    ^bb0(%l: !eco.value, %done: i1, %res: !eco.value):
      %t = eco.get_tag %l : !eco.value -> i32
      %nil = arith.constant 65533 : i32
      %isnil = arith.cmpi eq, %t, %nil : i32
      %s:3 = eco.case %isnil : i1 [1, 0] -> (!eco.value, i1, !eco.value) {case_kind = "bool"} {
        %true = arith.constant true
        eco.yield %l, %true, %l : !eco.value, i1, !eco.value
      }, {
        %h = eco.project.list_head %l : !eco.value -> i64
        %lt = arith.cmpi slt, %h, %lim : i64
        %u:3 = eco.case %lt : i1 [1, 0] -> (!eco.value, i1, !eco.value) {case_kind = "bool"} {
          %tl = eco.project.list_tail %l : !eco.value -> !eco.value
          %f = arith.constant false
          eco.yield %tl, %f, %res : !eco.value, i1, !eco.value
        }, {
          %true = arith.constant true
          eco.yield %l, %true, %l : !eco.value, i1, !eco.value
        }
        eco.yield %u#0, %u#1, %u#2 : !eco.value, i1, !eco.value
      }
      scf.yield %s#0, %s#1, %s#2 : !eco.value, i1, !eco.value
    }
    eco.return %r#2 : !eco.value
  }

  // The suffix from the last even element: a slot holding the best position so far (an escape slot whose
  // argument is a leaf of the result slot's tree), a tail used in both branches.
  func.func private @lastEvenSuffix(%xs: !eco.value) -> !eco.value {
    %false = arith.constant false
    %e = eco.constant Empty : !eco.value
    %r:4 = scf.while (%best = %e, %l = %xs, %done = %false, %res = %e) : (!eco.value, !eco.value, i1, !eco.value) -> (!eco.value, !eco.value, i1, !eco.value) {
      %true = arith.constant true
      %go = arith.xori %done, %true : i1
      scf.condition(%go) %best, %l, %done, %res : !eco.value, !eco.value, i1, !eco.value
    } do {
    ^bb0(%best: !eco.value, %l: !eco.value, %done: i1, %res: !eco.value):
      %t = eco.get_tag %l : !eco.value -> i32
      %c1 = arith.constant 1 : i32
      %iscons = arith.cmpi eq, %t, %c1 : i32
      %s:4 = eco.case %iscons : i1 [1, 0] -> (!eco.value, !eco.value, i1, !eco.value) {case_kind = "bool"} {
        %h = eco.project.list_head %l : !eco.value -> i64
        %tl = eco.project.list_tail %l : !eco.value -> !eco.value
        %c2 = arith.constant 2 : i64
        %m = eco.int.modby %c2, %h : i64
        %z = arith.constant 0 : i64
        %even = eco.int.eq %m, %z : i64
        %u:4 = eco.case %even : i1 [1, 0] -> (!eco.value, !eco.value, i1, !eco.value) {case_kind = "bool"} {
          %f = arith.constant false
          %e2 = eco.constant Empty : !eco.value
          eco.yield %l, %tl, %f, %e2 : !eco.value, !eco.value, i1, !eco.value
        }, {
          %f = arith.constant false
          %e2 = eco.constant Empty : !eco.value
          eco.yield %best, %tl, %f, %e2 : !eco.value, !eco.value, i1, !eco.value
        }
        eco.yield %u#0, %u#1, %u#2, %u#3 : !eco.value, !eco.value, i1, !eco.value
      }, {
        %true = arith.constant true
        eco.yield %best, %l, %true, %best : !eco.value, !eco.value, i1, !eco.value
      }
      scf.yield %s#0, %s#1, %s#2, %s#3 : !eco.value, !eco.value, i1, !eco.value
    }
    eco.return %r#3 : !eco.value
  }

  // sum over x in xs, k-th, of k * x * wsum ys: a walk with another walk nested in its after region.
  func.func private @nested(%xs: !eco.value, %ys: !eco.value) -> i64 {
    %z = arith.constant 0 : i64
    %one = arith.constant 1 : i64
    %r:3 = scf.while (%l = %xs, %k = %one, %acc = %z) : (!eco.value, i64, i64) -> (!eco.value, i64, i64) {
      %t = eco.get_tag %l : !eco.value -> i32
      %nil = arith.constant 65533 : i32
      %cons = arith.cmpi ne, %t, %nil : i32
      scf.condition(%cons) %l, %k, %acc : !eco.value, i64, i64
    } do {
    ^bb0(%l: !eco.value, %k: i64, %acc: i64):
      %h = eco.project.list_head %l : !eco.value -> i64
      %in:3 = scf.while (%m = %ys, %j = %one, %a = %z) : (!eco.value, i64, i64) -> (!eco.value, i64, i64) {
        %t2 = eco.get_tag %m : !eco.value -> i32
        %nil2 = arith.constant 65533 : i32
        %c2 = arith.cmpi ne, %t2, %nil2 : i32
        scf.condition(%c2) %m, %j, %a : !eco.value, i64, i64
      } do {
      ^bb0(%m: !eco.value, %j: i64, %a: i64):
        %y = eco.project.list_head %m : !eco.value -> i64
        %mt = eco.project.list_tail %m : !eco.value -> !eco.value
        %jy = eco.int.mul %j, %y : i64
        %a2 = eco.int.add %a, %jy : i64
        %j2 = eco.int.add %j, %one : i64
        scf.yield %mt, %j2, %a2 : !eco.value, i64, i64
      }
      %tl = eco.project.list_tail %l : !eco.value -> !eco.value
      %kh = eco.int.mul %k, %h : i64
      %p = eco.int.mul %kh, %in#2 : i64
      %acc2 = eco.int.add %acc, %p : i64
      %k2 = eco.int.add %k, %one : i64
      scf.yield %tl, %k2, %acc2 : !eco.value, i64, i64
    }
    eco.return %r#2 : i64
  }

  // The last element, with a look one element ahead (`x :: [] -> x; _ :: rest -> last rest`): the
  // look-ahead tail is only tested, so it stays a position.
  func.func private @lastOf(%xs: !eco.value) -> i64 {
    %false = arith.constant false
    %z = arith.constant 0 : i64
    %r:3 = scf.while (%l = %xs, %done = %false, %res = %z) : (!eco.value, i1, i64) -> (!eco.value, i1, i64) {
      %true = arith.constant true
      %go = arith.xori %done, %true : i1
      scf.condition(%go) %l, %done, %res : !eco.value, i1, i64
    } do {
    ^bb0(%l: !eco.value, %done: i1, %res: i64):
      %t = eco.get_tag %l : !eco.value -> i32
      %nil = arith.constant 65533 : i32
      %isnil = arith.cmpi eq, %t, %nil : i32
      %s:3 = eco.case %isnil : i1 [1, 0] -> (!eco.value, i1, i64) {case_kind = "bool"} {
        %true = arith.constant true
        eco.yield %l, %true, %z : !eco.value, i1, i64
      }, {
        %peek = eco.project.list_tail %l : !eco.value -> !eco.value
        %t2 = eco.get_tag %peek : !eco.value -> i32
        %last = arith.cmpi eq, %t2, %nil : i32
        %u:3 = eco.case %last : i1 [1, 0] -> (!eco.value, i1, i64) {case_kind = "bool"} {
          %h = eco.project.list_head %l : !eco.value -> i64
          %true = arith.constant true
          eco.yield %l, %true, %h : !eco.value, i1, i64
        }, {
          %tl = eco.project.list_tail %l : !eco.value -> !eco.value
          %f = arith.constant false
          eco.yield %tl, %f, %z : !eco.value, i1, i64
        }
        eco.yield %u#0, %u#1, %u#2 : !eco.value, i1, i64
      }
      scf.yield %s#0, %s#1, %s#2 : !eco.value, i1, i64
    }
    eco.return %r#2 : i64
  }

  // A step that is also tested (`case rest of [] -> ..`): sum * 1000 + the last element.
  func.func private @sumLast(%xs: !eco.value) -> i64 {
    %false = arith.constant false
    %z = arith.constant 0 : i64
    %r:4 = scf.while (%l = %xs, %acc = %z, %done = %false, %res = %z) : (!eco.value, i64, i1, i64) -> (!eco.value, i64, i1, i64) {
      %true = arith.constant true
      %go = arith.xori %done, %true : i1
      scf.condition(%go) %l, %acc, %done, %res : !eco.value, i64, i1, i64
    } do {
    ^bb0(%l: !eco.value, %acc: i64, %done: i1, %res: i64):
      %t = eco.get_tag %l : !eco.value -> i32
      %nil = arith.constant 65533 : i32
      %isnil = arith.cmpi eq, %t, %nil : i32
      %s:4 = eco.case %isnil : i1 [1, 0] -> (!eco.value, i64, i1, i64) {case_kind = "bool"} {
        %true = arith.constant true
        eco.yield %l, %acc, %true, %acc : !eco.value, i64, i1, i64
      }, {
        %h = eco.project.list_head %l : !eco.value -> i64
        %tl = eco.project.list_tail %l : !eco.value -> !eco.value
        %acc2 = eco.int.add %acc, %h : i64
        %t2 = eco.get_tag %tl : !eco.value -> i32
        %last = arith.cmpi eq, %t2, %nil : i32
        %u:4 = eco.case %last : i1 [1, 0] -> (!eco.value, i64, i1, i64) {case_kind = "bool"} {
          %true = arith.constant true
          %k = arith.constant 1000 : i64
          %m = eco.int.mul %acc2, %k : i64
          %v = eco.int.add %m, %h : i64
          eco.yield %tl, %acc2, %true, %v : !eco.value, i64, i1, i64
        }, {
          %f = arith.constant false
          eco.yield %tl, %acc2, %f, %z : !eco.value, i64, i1, i64
        }
        eco.yield %u#0, %u#1, %u#2, %u#3 : !eco.value, i64, i1, i64
      }
      scf.yield %s#0, %s#1, %s#2, %s#3 : !eco.value, i64, i1, i64
    }
    eco.return %r#3 : i64
  }

  // A walk dispatching on the list's constructor with eco.case (ctor: Rt.getTag of the node), summing
  // k * x_k; tags [1, 0xFFFD] (cons, then Empty).
  func.func private @caseWalk(%xs: !eco.value) -> i64 {
    %false = arith.constant false
    %z = arith.constant 0 : i64
    %one = arith.constant 1 : i64
    %r:4 = scf.while (%l = %xs, %k = %one, %acc = %z, %done = %false) : (!eco.value, i64, i64, i1) -> (!eco.value, i64, i64, i1) {
      %true = arith.constant true
      %go = arith.xori %done, %true : i1
      scf.condition(%go) %l, %k, %acc, %done : !eco.value, i64, i64, i1
    } do {
    ^bb0(%l: !eco.value, %k: i64, %acc: i64, %done: i1):
      %s:4 = eco.case %l : !eco.value [1, 65533] -> (!eco.value, i64, i64, i1) {case_kind = "ctor"} {
        %h = eco.project.list_head %l : !eco.value -> i64
        %tl = eco.project.list_tail %l : !eco.value -> !eco.value
        %m = eco.int.mul %k, %h : i64
        %acc2 = eco.int.add %acc, %m : i64
        %k2 = eco.int.add %k, %one : i64
        %f = arith.constant false
        eco.yield %tl, %k2, %acc2, %f : !eco.value, i64, i64, i1
      }, {
        %true = arith.constant true
        eco.yield %l, %k, %acc, %true : !eco.value, i64, i64, i1
      }
      scf.yield %s#0, %s#1, %s#2, %s#3 : !eco.value, i64, i64, i1
    }
    eco.return %r#2 : i64
  }

  // Float, Char and boxed heads.
  func.func private @wsumF(%xs: !eco.value) -> f64 {
    %z = arith.constant 0.0 : f64
    %one = arith.constant 1.0 : f64
    %r:3 = scf.while (%l = %xs, %k = %one, %acc = %z) : (!eco.value, f64, f64) -> (!eco.value, f64, f64) {
      %t = eco.get_tag %l : !eco.value -> i32
      %nil = arith.constant 65533 : i32
      %cons = arith.cmpi ne, %t, %nil : i32
      scf.condition(%cons) %l, %k, %acc : !eco.value, f64, f64
    } do {
    ^bb0(%l: !eco.value, %k: f64, %acc: f64):
      %h = eco.project.list_head %l : !eco.value -> f64
      %tl = eco.project.list_tail %l : !eco.value -> !eco.value
      %m = arith.mulf %k, %h : f64
      %acc2 = arith.addf %acc, %m : f64
      %k2 = arith.addf %k, %one : f64
      scf.yield %tl, %k2, %acc2 : !eco.value, f64, f64
    }
    eco.return %r#2 : f64
  }
  func.func private @wsumC(%xs: !eco.value) -> i64 {
    %z = arith.constant 0 : i64
    %one = arith.constant 1 : i64
    %r:3 = scf.while (%l = %xs, %k = %one, %acc = %z) : (!eco.value, i64, i64) -> (!eco.value, i64, i64) {
      %t = eco.get_tag %l : !eco.value -> i32
      %nil = arith.constant 65533 : i32
      %cons = arith.cmpi ne, %t, %nil : i32
      scf.condition(%cons) %l, %k, %acc : !eco.value, i64, i64
    } do {
    ^bb0(%l: !eco.value, %k: i64, %acc: i64):
      %h = eco.project.list_head %l : !eco.value -> i32
      %tl = eco.project.list_tail %l : !eco.value -> !eco.value
      %hl = arith.extui %h : i32 to i64
      %m = eco.int.mul %k, %hl : i64
      %acc2 = eco.int.add %acc, %m : i64
      %k2 = eco.int.add %k, %one : i64
      scf.yield %tl, %k2, %acc2 : !eco.value, i64, i64
    }
    eco.return %r#2 : i64
  }
  func.func private @wsumO(%xs: !eco.value) -> i64 {
    %z = arith.constant 0 : i64
    %one = arith.constant 1 : i64
    %r:3 = scf.while (%l = %xs, %k = %one, %acc = %z) : (!eco.value, i64, i64) -> (!eco.value, i64, i64) {
      %t = eco.get_tag %l : !eco.value -> i32
      %nil = arith.constant 65533 : i32
      %cons = arith.cmpi ne, %t, %nil : i32
      scf.condition(%cons) %l, %k, %acc : !eco.value, i64, i64
    } do {
    ^bb0(%l: !eco.value, %k: i64, %acc: i64):
      %h = eco.project.list_head %l : !eco.value -> !eco.value
      %tl = eco.project.list_tail %l : !eco.value -> !eco.value
      %x = eco.project.custom %h[0] : !eco.value -> i64
      %m = eco.int.mul %k, %x : i64
      %acc2 = eco.int.add %acc, %m : i64
      %k2 = eco.int.add %k, %one : i64
      scf.yield %tl, %k2, %acc2 : !eco.value, i64, i64
    }
    eco.return %r#2 : i64
  }

  // Per-element side effects in a walk: their order is the list's.
  func.func private @logWalk(%xs: !eco.value) -> i64 {
    %z = arith.constant 0 : i64
    %r:2 = scf.while (%l = %xs, %n = %z) : (!eco.value, i64) -> (!eco.value, i64) {
      %t = eco.get_tag %l : !eco.value -> i32
      %nil = arith.constant 65533 : i32
      %cons = arith.cmpi ne, %t, %nil : i32
      scf.condition(%cons) %l, %n : !eco.value, i64
    } do {
    ^bb0(%l: !eco.value, %n: i64):
      %h = eco.project.list_head %l : !eco.value -> i64
      eco.dbg %h : i64
      %tl = eco.project.list_tail %l : !eco.value -> !eco.value
      %one = arith.constant 1 : i64
      %n2 = eco.int.add %n, %one : i64
      scf.yield %tl, %n2 : !eco.value, i64
    }
    eco.return %r#1 : i64
  }

  // length by non-tail recursion: not a loop, so list_tail stays Cons.tail().
  func.func private @lenRec(%xs: !eco.value) -> i64 {
    %t = eco.get_tag %xs : !eco.value -> i32
    %c1 = arith.constant 1 : i32
    %iscons = arith.cmpi eq, %t, %c1 : i32
    %r = eco.case %iscons : i1 [1, 0] -> (i64) {case_kind = "bool"} {
      %tl = eco.project.list_tail %xs : !eco.value -> !eco.value
      %m = "eco.call"(%tl) <{callee = @lenRec}> : (!eco.value) -> i64
      %one = arith.constant 1 : i64
      %m1 = eco.int.add %m, %one : i64
      eco.yield %m1 : i64
    }, {
      %zero = arith.constant 0 : i64
      eco.yield %zero : i64
    }
    eco.return %r : i64
  }

  // Template callees.
  func.func private @dbl(%x: i64) -> i64 {
    %r = eco.int.add %x, %x : i64
    eco.return %r : i64
  }
  func.func private @logId(%x: i64) -> i64 {
    eco.dbg %x : i64
    eco.return %x : i64
  }
  func.func private @toF(%x: i64) -> f64 {
    %f = arith.sitofp %x : i64 to f64
    eco.return %f : f64
  }
  func.func private @toC(%x: i64) -> i32 {
    %c64 = arith.constant 64 : i64
    %y = eco.int.add %x, %c64 : i64
    %c = arith.trunci %y : i64 to i32
    eco.return %c : i32
  }
  func.func private @just(%x: i64) -> !eco.value {
    %j = eco.construct.custom(%x) <tag = 0, size = 1, constructor = "Just", slot_kinds = [1]> : (i64) -> !eco.value
    eco.return %j : !eco.value
  }
  func.func private @justVal(%j: !eco.value, %acc: i64) -> i64 {
    %x = eco.project.custom %j[0] : !eco.value -> i64
    %c3 = arith.constant 3 : i64
    %a3 = eco.int.mul %acc, %c3 : i64
    %r = eco.int.add %a3, %x : i64
    %m = arith.constant 1000003 : i64
    %rm = eco.int.modby %m, %r : i64
    eco.return %rm : i64
  }
  // acc * 3 + x (mod 1000003): order-sensitive.
  func.func private @step3(%x: i64, %acc: i64) -> i64 {
    %c3 = arith.constant 3 : i64
    %a3 = eco.int.mul %acc, %c3 : i64
    %r = eco.int.add %a3, %x : i64
    %m = arith.constant 1000003 : i64
    %rm = eco.int.modby %m, %r : i64
    eco.return %rm : i64
  }
  func.func private @odd(%x: i64) -> !eco.value {
    %c2 = arith.constant 2 : i64
    %m = eco.int.modby %c2, %x : i64
    %one = arith.constant 1 : i64
    %e = eco.int.eq %m, %one : i64
    %b = eco.box %e : i1 -> !eco.value
    eco.return %b : !eco.value
  }
  // Logs x; True when x >= 3.
  func.func private @ge3Log(%x: i64) -> !eco.value {
    eco.dbg %x : i64
    %c3 = arith.constant 3 : i64
    %e = eco.int.ge %x, %c3 : i64
    %b = eco.box %e : i1 -> !eco.value
    eco.return %b : !eco.value
  }
  func.func private @pos(%x: i64) -> !eco.value {
    %z = arith.constant 0 : i64
    %e = eco.int.gt %x, %z : i64
    %b = eco.box %e : i1 -> !eco.value
    eco.return %b : !eco.value
  }
  func.func private @idxMul(%i: i64, %x: i64) -> i64 {
    %r = eco.int.mul %i, %x : i64
    eco.return %r : i64
  }
  func.func private @sub2(%x: i64, %y: i64) -> i64 {
    %r = eco.int.sub %x, %y : i64
    eco.return %r : i64
  }
  // Just (x / 3) when x is a multiple of 3.
  func.func private @third(%x: i64) -> !eco.value {
    %c3 = arith.constant 3 : i64
    %m = eco.int.modby %c3, %x : i64
    %z = arith.constant 0 : i64
    %e = eco.int.eq %m, %z : i64
    %r = eco.case %e : i1 [1, 0] -> (!eco.value) {case_kind = "bool"} {
      %h = eco.int.div %x, %c3 : i64
      %j = eco.construct.custom(%h) <tag = 0, size = 1, constructor = "Just", slot_kinds = [1]> : (i64) -> !eco.value
      eco.yield %j : !eco.value
    }, {
      %n = "eco.constant.null_cons"() {tag = 1 : i64} : () -> !eco.value
      eco.yield %n : !eco.value
    }
    eco.return %r : !eco.value
  }

  func.func @main() -> i64 {
    %c40 = arith.constant 40 : i64
    %c6 = arith.constant 6 : i64
    %c25 = arith.constant 25 : i64
    %p0 = arith.constant 0 : i64
    %xs = "eco.call"(%c40) <{callee = @built}> : (i64) -> !eco.value
    %six = "eco.call"(%c6) <{callee = @built}> : (i64) -> !eco.value
    %ys = "eco.call"(%c25) <{callee = @built}> : (i64) -> !eco.value

    // Cursor walks over xs = [1 .. 40]: wsum, ctor dispatch, no-head length, non-loop length, last.
    %w1 = "eco.call"(%xs) <{callee = @wsum}> : (!eco.value) -> i64
    eco.dbg %w1 : i64
    %w2 = "eco.call"(%xs) <{callee = @caseWalk}> : (!eco.value) -> i64
    eco.dbg %w2 : i64
    %w3 = "eco.call"(%xs) <{callee = @lenw}> : (!eco.value) -> i64
    eco.dbg %w3 : i64
    %w4 = "eco.call"(%xs) <{callee = @lenRec}> : (!eco.value) -> i64
    eco.dbg %w4 : i64
    %last = "eco.call"(%xs) <{callee = @lastOf}> : (!eco.value) -> i64
    eco.dbg %last : i64
    %sl = "eco.call"(%xs) <{callee = @sumLast}> : (!eco.value) -> i64
    eco.dbg %sl : i64

    // dropWhile (< k), the rest escaping the loop: k = 4 (head 4, length 37, wsum), 31 (head 31,
    // length 10), 0 (the list itself), 100 (Empty), and the rest's own tail.
    %k4 = arith.constant 4 : i64
    %d4 = "eco.call"(%xs, %k4) <{callee = @dropLt}> : (!eco.value, i64) -> !eco.value
    %h4 = eco.project.list_head %d4 : !eco.value -> i64
    eco.dbg %h4 : i64
    %l4 = "eco.call"(%d4) <{callee = @lenRec}> : (!eco.value) -> i64
    eco.dbg %l4 : i64
    %ws4 = "eco.call"(%d4) <{callee = @wsum}> : (!eco.value) -> i64
    eco.dbg %ws4 : i64
    %t4 = eco.project.list_tail %d4 : !eco.value -> !eco.value
    %ht4 = eco.project.list_head %t4 : !eco.value -> i64
    eco.dbg %ht4 : i64
    %c31 = arith.constant 31 : i64
    %d31 = "eco.call"(%xs, %c31) <{callee = @dropLt}> : (!eco.value, i64) -> !eco.value
    %h31 = eco.project.list_head %d31 : !eco.value -> i64
    eco.dbg %h31 : i64
    %l31 = "eco.call"(%d31) <{callee = @lenw}> : (!eco.value) -> i64
    eco.dbg %l31 : i64
    %d0 = "eco.call"(%xs, %p0) <{callee = @dropLt}> : (!eco.value, i64) -> !eco.value
    %l0 = "eco.call"(%d0) <{callee = @lenw}> : (!eco.value) -> i64
    eco.dbg %l0 : i64
    %c100 = arith.constant 100 : i64
    %dall = "eco.call"(%xs, %c100) <{callee = @dropLt}> : (!eco.value, i64) -> !eco.value
    %lall = "eco.call"(%dall) <{callee = @lenw}> : (!eco.value) -> i64
    eco.dbg %lall : i64

    // The suffix from the last even element of [1 .. 40] ([40]) and of its reverse ([2, 1]).
    %le = "eco.call"(%xs) <{callee = @lastEvenSuffix}> : (!eco.value) -> !eco.value
    %lel = "eco.call"(%le) <{callee = @lenw}> : (!eco.value) -> i64
    eco.dbg %lel : i64
    %leh = eco.project.list_head %le : !eco.value -> i64
    eco.dbg %leh : i64
    %rev = "eco.list.reverse"(%xs) {kind = 1 : i64} : (!eco.value) -> !eco.value
    %re = "eco.call"(%rev) <{callee = @lastEvenSuffix}> : (!eco.value) -> !eco.value
    %rel = "eco.call"(%re) <{callee = @lenw}> : (!eco.value) -> i64
    eco.dbg %rel : i64
    %rew = "eco.call"(%re) <{callee = @wsum}> : (!eco.value) -> i64
    eco.dbg %rew : i64

    // Nested walks.
    %nz = "eco.call"(%xs, %six) <{callee = @nested}> : (!eco.value, !eco.value) -> i64
    eco.dbg %nz : i64

    // Float, Char and boxed lists made by the map templates (ListBuilder), walked.
    %tofp = "eco.papCreate"() {arity = 1 : i64, function = @toF, num_captured = 0 : i64} : () -> !eco.value
    %fs = "eco.list.map"(%tofp, %xs) {callee = @toF, in_kinds = array<i64: 1>, result_kind = 2 : i64} : (!eco.value, !eco.value) -> !eco.value
    %wf = "eco.call"(%fs) <{callee = @wsumF}> : (!eco.value) -> f64
    eco.dbg %wf : f64
    %tocp = "eco.papCreate"() {arity = 1 : i64, function = @toC, num_captured = 0 : i64} : () -> !eco.value
    %cs = "eco.list.map"(%tocp, %xs) {callee = @toC, in_kinds = array<i64: 1>, result_kind = 3 : i64} : (!eco.value, !eco.value) -> !eco.value
    %wc = "eco.call"(%cs) <{callee = @wsumC}> : (!eco.value) -> i64
    eco.dbg %wc : i64
    %jp = "eco.papCreate"() {arity = 1 : i64, function = @just, num_captured = 0 : i64} : () -> !eco.value
    %os = "eco.list.map"(%jp, %xs) {callee = @just, in_kinds = array<i64: 1>, result_kind = 0 : i64} : (!eco.value, !eco.value) -> !eco.value
    %wo = "eco.call"(%os) <{callee = @wsumO}> : (!eco.value) -> i64
    eco.dbg %wo : i64

    // Templates over runtime-built lists: map, filter, indexed_map, map2 (40 with 6, 25 with 40),
    // foldl, foldr, foldl over the boxed list, filter_map.
    %dp = "eco.papCreate"() {arity = 1 : i64, function = @dbl, num_captured = 0 : i64} : () -> !eco.value
    %dbls = "eco.list.map"(%dp, %xs) {callee = @dbl, in_kinds = array<i64: 1>, result_kind = 1 : i64} : (!eco.value, !eco.value) -> !eco.value
    %wd = "eco.call"(%dbls) <{callee = @wsum}> : (!eco.value) -> i64
    eco.dbg %wd : i64
    %oddp = "eco.papCreate"() {arity = 1 : i64, function = @odd, num_captured = 0 : i64} : () -> !eco.value
    %odds = "eco.list.filter"(%oddp, %xs) {callee = @odd, in_kinds = array<i64: 1>, result_kind = 0 : i64} : (!eco.value, !eco.value) -> !eco.value
    %wodd = "eco.call"(%odds) <{callee = @wsum}> : (!eco.value) -> i64
    eco.dbg %wodd : i64
    %imp = "eco.papCreate"() {arity = 2 : i64, function = @idxMul, num_captured = 0 : i64} : () -> !eco.value
    %im = "eco.list.indexed_map"(%imp, %xs) {callee = @idxMul, in_kinds = array<i64: 1>, result_kind = 1 : i64} : (!eco.value, !eco.value) -> !eco.value
    %wim = "eco.call"(%im) <{callee = @wsum}> : (!eco.value) -> i64
    eco.dbg %wim : i64
    %m2p = "eco.papCreate"() {arity = 2 : i64, function = @sub2, num_captured = 0 : i64} : () -> !eco.value
    %m2 = "eco.list.map2"(%m2p, %xs, %six) {callee = @sub2, in_kinds = array<i64: 1, 1>, result_kind = 1 : i64} : (!eco.value, !eco.value, !eco.value) -> !eco.value
    %lm2 = "eco.call"(%m2) <{callee = @lenw}> : (!eco.value) -> i64
    eco.dbg %lm2 : i64
    %m2b = "eco.list.map2"(%m2p, %ys, %dbls) {callee = @sub2, in_kinds = array<i64: 1, 1>, result_kind = 1 : i64} : (!eco.value, !eco.value, !eco.value) -> !eco.value
    %wm2 = "eco.call"(%m2b) <{callee = @wsum}> : (!eco.value) -> i64
    eco.dbg %wm2 : i64
    %sp = "eco.papCreate"() {arity = 2 : i64, function = @step3, num_captured = 0 : i64} : () -> !eco.value
    %fl = "eco.list.foldl"(%sp, %p0, %xs) {callee = @step3, in_kinds = array<i64: 1>, result_kind = 0 : i64} : (!eco.value, i64, !eco.value) -> i64
    eco.dbg %fl : i64
    %fr = "eco.list.foldr"(%sp, %p0, %xs) {callee = @step3, in_kinds = array<i64: 1>, result_kind = 0 : i64} : (!eco.value, i64, !eco.value) -> i64
    eco.dbg %fr : i64
    %ow = "eco.papCreate"() {arity = 2 : i64, function = @justVal, num_captured = 0 : i64} : () -> !eco.value
    %fo = "eco.list.foldl"(%ow, %p0, %os) {callee = @justVal, in_kinds = array<i64: 0>, result_kind = 0 : i64} : (!eco.value, i64, !eco.value) -> i64
    eco.dbg %fo : i64
    %tp = "eco.papCreate"() {arity = 1 : i64, function = @third, num_captured = 0 : i64} : () -> !eco.value
    %fm = "eco.list.filter_map"(%tp, %xs) ({
    ^bb0(%fa: !eco.value):
      %ft = eco.get_tag %fa : !eco.value -> i32
      %f0 = arith.constant 0 : i32
      %fj = arith.cmpi eq, %ft, %f0 : i32
      "eco.list.unwrap_yield"(%fj) : (i1) -> ()
    }, {
    ^bb0(%fb: !eco.value):
      %fp = eco.project.custom %fb[0] : !eco.value -> i64
      "eco.list.unwrap_yield"(%fp) : (i64) -> ()
    }) {callee = @third, in_kinds = array<i64: 1>, result_kind = 1 : i64} : (!eco.value, !eco.value) -> !eco.value
    %wfm = "eco.call"(%fm) <{callee = @wsum}> : (!eco.value) -> i64
    eco.dbg %wfm : i64

    // Callback order on a runtime-built [1 .. 6]: map logs 1 .. 6, then a walk logs the result's
    // elements; any (>= 3, logging) stops at 3; all (> 0) over 40 elements.
    %lp = "eco.papCreate"() {arity = 1 : i64, function = @logId, num_captured = 0 : i64} : () -> !eco.value
    %lm = "eco.list.map"(%lp, %six) {callee = @logId, in_kinds = array<i64: 1>, result_kind = 1 : i64} : (!eco.value, !eco.value) -> !eco.value
    %lmw = "eco.call"(%lm) <{callee = @logWalk}> : (!eco.value) -> i64
    eco.dbg %lmw : i64
    %gp = "eco.papCreate"() {arity = 1 : i64, function = @ge3Log, num_captured = 0 : i64} : () -> !eco.value
    %an = "eco.list.any"(%gp, %six) {callee = @ge3Log, in_kinds = array<i64: 1>, result_kind = 0 : i64} : (!eco.value, !eco.value) -> !eco.value
    %anyi = eco.unbox %an : !eco.value -> i1
    %anyl = arith.extui %anyi : i1 to i64
    eco.dbg %anyl : i64
    %pp = "eco.papCreate"() {arity = 1 : i64, function = @pos, num_captured = 0 : i64} : () -> !eco.value
    %al = "eco.list.all"(%pp, %xs) {callee = @pos, in_kinds = array<i64: 1>, result_kind = 0 : i64} : (!eco.value, !eco.value) -> !eco.value
    %alli = eco.unbox %al : !eco.value -> i1
    %alll = arith.extui %alli : i1 to i64
    eco.dbg %alll : i64
    eco.return %p0 : i64
  }
}
