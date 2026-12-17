// RUN: not --status=125 %ecoc %s -emit=jit -forbid-primitive-boxes 2>&1 | %FileCheck %s
// UNSETENV: ECO_JIT_EAGER ECO_RUNNER_FLAGS
//
// The lazy JIT's late-failure control (plans/eco-run-jit-05-lazy-engine.md, Design 14, M33g,
// M35b; reused by 07 and 10, lazy and eager). main prints, then calls @broken from a block that
// is not certain to run (it depends on @take_broken), so @broken is in a unit of its own,
// lowered on that first call. Its inline assembly is not a valid instruction: code generation
// reports the error through the unit's LLVMContext handler, the unit fails, and the run ends
// with status 125 and one line naming the function and the assembler's message, after the
// output main printed. The run is lazy whatever the environment says (UNSETENV): in eager mode
// the unit fails before main, which ecoc reports as a load error (status 1, no output). No Int,
// Float or Char reaches a boxed position (REP_BOX_002), so the
// fixture behaves the same under ecoc and eco-run. There is no fault-injection variable.
//
// CHECK: [eco.dbg] 1
// CHECK: eco-run: cannot lower or link broken: {{.*}}invalid instruction mnemonic 'eco_not_an_instruction'
// CHECK-NOT: main() returned

module {
  llvm.mlir.global internal @take_broken(1 : i64) : i64
  llvm.func @broken() -> i64 {
    llvm.inline_asm has_side_effects "eco_not_an_instruction", "" : () -> ()
    %r = llvm.mlir.constant(7 : i64) : i64
    llvm.return %r : i64
  }
  func.func @main() -> i64 {
    %c1 = arith.constant 1 : i64
    eco.dbg %c1 : i64
    %p = llvm.mlir.addressof @take_broken : !llvm.ptr
    %f = llvm.load %p : !llvm.ptr -> i64
    %z = arith.constant 0 : i64
    %on = arith.cmpi ne, %f, %z : i64
    cf.cond_br %on, ^call, ^skip
  ^call:
    %r = llvm.call @broken() : () -> i64
    return %r : i64
  ^skip:
    return %z : i64
  }
}
