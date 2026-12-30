// RUN: not %ecoc %s -emit=mlir-llvm 2>&1 | %FileCheck %s
//
// The compiler puts `eco.ordinary_maybes` on `@main` when the program holds every `Maybe` in the ordinary form, as with
// `repr.nullableMaybe` off. The native kernels take some of them in the nullable form only, so the lowering refuses the
// program and gives the attribute's text as the reason. test/jvm/lowering/ordinary-maybes.mlir has the same program for
// the JVM, which takes it.
//
// CHECK: error: this program cannot be compiled to native code: it was compiled with the setting x off, and the native kernels cannot read its Maybe values

module {
  func.func @main() -> !eco.value attributes {eco.ordinary_maybes = "it was compiled with the setting x off"} {
    %c = arith.constant 7 : i64
    eco.dbg %c : i64
    %unit = eco.constant Empty : !eco.value
    eco.return %unit : !eco.value
  }
}
