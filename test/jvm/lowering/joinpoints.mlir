// eco.joinpoint / eco.jump as the native general lowering (EcoToLLVMControlFlow.cpp
// JoinpointOpLowering): the continuation runs first, a jump passes its operands to the body's
// arguments and branches to it, and an eco.return directly in a joinpoint region continues after
// that joinpoint (its operands, if any, are dropped). The verifier allows eco.jump and eco.return
// only directly in joinpoint and function regions (a case alternative must yield). A two-way case
// inside a joinpoint takes the general rule (first matching tag, else the last region).
// Expected output: native `ecoc -emit=jit` (2026-12-12), its banner lines aside.
// CHECK: [eco.dbg] 3
// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 100
// CHECK: [eco.dbg] 5
// CHECK: [eco.dbg] 100
// CHECK: [eco.dbg] 2
// CHECK: [eco.dbg] "after"
module {
  func.func @main() {
    %c1 = arith.constant 1 : i64
    %c3 = arith.constant 3 : i64
    %c100 = arith.constant 100 : i64
    eco.joinpoint 0(%n: i64, %a: i64, %b: i64) {
      eco.dbg %n, %a, %b : i64, i64, i64
      eco.return
    } continuation {
      eco.jump 0(%c3, %c1, %c100 : i64, i64, i64)
    }
    eco.joinpoint 1(%x: i64) {
      eco.joinpoint 2(%y: i64) {
        %s = eco.int.add %x, %y : i64
        eco.dbg %s : i64
        %sel = eco.case %s : i64 [7, 4] -> (i64) {case_kind = "int"} {
          eco.yield %c1 : i64
        }, {
          eco.yield %c100 : i64
        }
        eco.dbg %sel : i64
        eco.return
      } continuation {
        eco.jump 2(%c3 : i64)
      }
      eco.dbg %x : i64
      eco.return
    } continuation {
      %c2 = arith.constant 2 : i64
      eco.jump 1(%c2 : i64)
    }
    %str = eco.string_literal "after" : !eco.value
    eco.dbg %str : !eco.value
    return
  }
}
