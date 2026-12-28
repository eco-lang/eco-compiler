// RUN: env ECO_JIT_UNIT_MAX_OPS=1024 %ecoc %s -emit=unit-plan 2>&1 | %FileCheck %s
// RUN: env ECO_JIT_UNIT_MAX_OPS=24 %ecoc %s -emit=unit-plan 2>&1 | %FileCheck %s --check-prefix=CAP
//
// Sole-caller trees (plans/incremental-front-end-03-order-free-output.md B8d, CGEN_106), with
// larger units allowed: a function
// joins the unit of its only direct caller when the call is certain to run and nothing else names it;
// otherwise it heads a unit of its own. The members after the head are in name order.
// - @leafA and @leafB have one caller each (@mid, @main) and join; @mid joins main, and takes @leafA
//   with it (a tree).
// - @shared is called by @main and by @other: two callers, its own unit (before, the first head
//   in the walk took it).
// - @taken is called by @main only, but its address is taken in @other: its own unit.
// - @viaGlobal is called by @main only, but a global's initialiser names it: its own unit.
// - @cond is called by @main only, in an `if` arm: not certain, its own unit.
// - @other is reached from main only in the `if` arm, so it heads a unit too.
// Under a cap of 24 ops main's children are taken in name order: @leafB fits, @mid with @leafA
// does not and heads a unit with its subtree; nothing outside the tree moves.
//
// CHECK: unit 0 ops {{[0-9]+}}: eco_main leafA leafB mid
// CHECK-DAG: unit {{[0-9]+}} ops {{[0-9]+}}: shared{{$}}
// CHECK-DAG: unit {{[0-9]+}} ops {{[0-9]+}}: taken{{$}}
// CHECK-DAG: unit {{[0-9]+}} ops {{[0-9]+}}: viaGlobal{{$}}
// CHECK-DAG: unit {{[0-9]+}} ops {{[0-9]+}}: cond{{$}}
// CHECK-DAG: unit {{[0-9]+}} ops {{[0-9]+}}: other{{$}}
// CHECK: units: 6
//
// CAP: unit 0 ops {{[0-9]+}}: eco_main leafB
// CAP-DAG: unit {{[0-9]+}} ops {{[0-9]+}}: mid leafA
// CAP: units: 7
module {
  llvm.mlir.global internal @fnptr() {addr_space = 0 : i32} : !llvm.ptr {
    %a = llvm.mlir.addressof @viaGlobal : !llvm.ptr
    llvm.return %a : !llvm.ptr
  }
  llvm.func @leafA(%x: i64) -> i64 {
    %one = llvm.mlir.constant(1 : i64) : i64
    %r = llvm.add %x, %one : i64
    llvm.return %r : i64
  }
  llvm.func @leafB(%x: i64) -> i64 {
    %two = llvm.mlir.constant(2 : i64) : i64
    %r = llvm.mul %x, %two : i64
    llvm.return %r : i64
  }
  llvm.func @mid(%x: i64) -> i64 {
    %r = llvm.call @leafA(%x) : (i64) -> i64
    llvm.return %r : i64
  }
  llvm.func @shared(%x: i64) -> i64 {
    llvm.return %x : i64
  }
  llvm.func @taken(%x: i64) -> i64 {
    llvm.return %x : i64
  }
  llvm.func @viaGlobal(%x: i64) -> i64 {
    llvm.return %x : i64
  }
  llvm.func @cond(%x: i64) -> i64 {
    llvm.return %x : i64
  }
  llvm.func @other(%x: i64) -> i64 {
    %p = llvm.mlir.addressof @taken : !llvm.ptr
    %q = llvm.ptrtoint %p : !llvm.ptr to i64
    %r = llvm.call @shared(%q) : (i64) -> i64
    llvm.return %r : i64
  }
  llvm.func @main() -> i64 {
    %ten = llvm.mlir.constant(10 : i64) : i64
    %a = llvm.call @mid(%ten) : (i64) -> i64
    %b = llvm.call @leafB(%a) : (i64) -> i64
    %c = llvm.call @shared(%b) : (i64) -> i64
    %d = llvm.call @taken(%c) : (i64) -> i64
    %e = llvm.call @viaGlobal(%d) : (i64) -> i64
    %big = llvm.icmp "sgt" %e, %ten : i64
    llvm.cond_br %big, ^then, ^done(%e : i64)
  ^then:
    %f = llvm.call @cond(%e) : (i64) -> i64
    %g = llvm.call @other(%f) : (i64) -> i64
    %fp = llvm.mlir.addressof @fnptr : !llvm.ptr
    %h = llvm.load %fp : !llvm.ptr -> i64
    %i = llvm.add %g, %h : i64
    llvm.br ^done(%i : i64)
  ^done(%r: i64):
    llvm.return %r : i64
  }
}
