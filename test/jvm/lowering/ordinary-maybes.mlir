// `eco.ordinary_maybes` on `@main` says that the program holds every `Maybe` in the ordinary form, which is what the
// JVM's kernels take. The native back end refuses such a program (test/codegen/ordinary_maybes_refused.mlir).
// CHECK: [eco.dbg] 7
module {
  func.func @main() -> !eco.value attributes {eco.ordinary_maybes = "it was compiled with the setting x off"} {
    %c = arith.constant 7 : i64
    eco.dbg %c : i64
    %unit = eco.constant Empty : !eco.value
    eco.return %unit : !eco.value
  }
}
