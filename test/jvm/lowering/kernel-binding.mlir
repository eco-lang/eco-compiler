// The kernel binding table (E1; JvmSymbols.cpp kernelBindingRules): Elm_Kernel_<M>_<n> ->
// eco.kernel.explorations.<jpkg>.<M>.<n> when an elm-explorations row (one per package, each with a
// module list, all before the Elm_Kernel_ catch-all) lists <M>, else eco.kernel.elm.<M>.<n> (MJS,
// linear-algebra's module, binds to eco/kernel/explorations/linearalgebra/, WebGL and Texture, webgl's, to
// eco/kernel/explorations/webgl/, HtmlAsJson, one of test's,
// to eco/kernel/explorations/test/, Markdown to eco/kernel/explorations/markdown/, Benchmark to
// eco/kernel/explorations/benchmark/; the elm/* cases below must
// keep binding to eco/kernel/elm/), Eco_Kernel_<M>_<n> -> eco.kernel.{eco,system,experimental}.<M>.<n> by the
// module table (MVar in eco, Bitmap and FNV in system), and
// Eco_System_registerManager_<Home> -> eco.kernel.system.Managers.registerManager_<Home>; descriptors
// from the declarations. The calls sit in a region that does not run, so no kernel class needs to
// exist (the JVM resolves a method only when the call first runs). A kernel in closure position
// gets a closure class named after its symbol (closures-and-calls.md §6.9). A function name that is a Java
// reserved word, `_` or a literal (true, false, null) gets `_` appended; contextual keywords do not.
// MAP: Eco_Kernel_MVar_new	eco/kernel/eco/MVar.new_	()Ljava/lang/Object;	kernel
// MAP: Elm_Kernel_Probe_null	eco/kernel/elm/Probe.null_	()Ljava/lang/Object;	kernel
// MAP: Elm_Kernel_Probe_var	eco/kernel/elm/Probe.var	()Ljava/lang/Object;	kernel
// MAP: Eco_Kernel_Bitmap_index	eco/kernel/system/Bitmap.index	(JJ)J	kernel
// MAP: @closure	eco/program/fn/Eco_Kernel_Bitmap_index	Eco_Kernel_Bitmap_index	captures=0	stage=2	sig=JJ_J	instance
// MAP: Eco_System_registerManager_Http_Server	eco/kernel/system/Managers.registerManager_Http_Server	()Ljava/lang/Object;	kernel
// MAP: Elm_Kernel_Basics_identity	eco/kernel/elm/Basics.identity	(Ljava/lang/Object;)Ljava/lang/Object;	kernel
// MAP: Eco_Kernel_FNV_hashed_Int	eco/kernel/system/FNV.hashed_Int	(J)Ljava/lang/Object;	kernel
// MAP: Elm_Kernel_MJS_v2	eco/kernel/explorations/linearalgebra/MJS.v2	(DD)Ljava/lang/Object;	kernel
// MAP: Elm_Kernel_MJS_v3getX	eco/kernel/explorations/linearalgebra/MJS.v3getX	(Ljava/lang/Object;)D	kernel
// MAP: Elm_Kernel_WebGL_shader	eco/kernel/explorations/webgl/WebGL.shader	(Ljava/lang/Object;Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;	kernel
// MAP: Elm_Kernel_Texture_load	eco/kernel/explorations/webgl/Texture.load	(JJJJLjava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;	kernel
// MAP: Elm_Kernel_HtmlAsJson_toJson	eco/kernel/explorations/test/HtmlAsJson.toJson	(Ljava/lang/Object;)Ljava/lang/Object;	kernel
// MAP: Elm_Kernel_Markdown_toHtml	eco/kernel/explorations/markdown/Markdown.toHtml	(Ljava/lang/Object;Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;	kernel
// MAP: Elm_Kernel_Benchmark_sample	eco/kernel/explorations/benchmark/Benchmark.sample	(JLjava/lang/Object;)Ljava/lang/Object;	kernel
// CHECK: [eco.dbg] 0
module {
  func.func private @Eco_Kernel_Bitmap_index(%a: i64, %b: i64) -> i64 attributes {is_kernel = true}
  func.func private @Eco_Kernel_FNV_hashed_Int(%a: i64) -> !eco.value attributes {is_kernel = true}
  func.func private @Eco_System_registerManager_Http_Server() -> !eco.value attributes {is_kernel = true}
  func.func private @Eco_Kernel_MVar_new() -> !eco.value attributes {is_kernel = true}
  func.func private @Elm_Kernel_Probe_null() -> !eco.value attributes {is_kernel = true}
  func.func private @Elm_Kernel_Probe_var() -> !eco.value attributes {is_kernel = true}
  func.func private @Elm_Kernel_Basics_identity(%a: !eco.value) -> !eco.value attributes {is_kernel = true}
  func.func private @Elm_Kernel_MJS_v2(%a: f64, %b: f64) -> !eco.value attributes {is_kernel = true}
  func.func private @Elm_Kernel_MJS_v3getX(%a: !eco.value) -> f64 attributes {is_kernel = true}
  func.func private @Elm_Kernel_WebGL_shader(%a: !eco.value, %b: !eco.value, %c: !eco.value) -> !eco.value attributes {is_kernel = true}
  func.func private @Elm_Kernel_Texture_load(%a: i64, %b: i64, %c: i64, %d: i64, %e: !eco.value, %f: !eco.value) -> !eco.value attributes {is_kernel = true}
  func.func private @Elm_Kernel_HtmlAsJson_toJson(%a: !eco.value) -> !eco.value attributes {is_kernel = true}
  func.func private @Elm_Kernel_Markdown_toHtml(%a: !eco.value, %b: !eco.value, %c: !eco.value) -> !eco.value attributes {is_kernel = true}
  func.func private @Elm_Kernel_Benchmark_sample(%a: i64, %b: !eco.value) -> !eco.value attributes {is_kernel = true}

  func.func @main() -> i64 {
    %false = arith.constant false
    %c3 = arith.constant 3 : i64
    %r = eco.case %false : i1 [0, 1] -> (i64) {case_kind = "ctor"} {
      %z = arith.constant 0 : i64
      eco.yield %z : i64
    }, {
      %m = "eco.call"() {callee = @Eco_System_registerManager_Http_Server} : () -> !eco.value
      %mv = "eco.call"() {callee = @Eco_Kernel_MVar_new} : () -> !eco.value
      %n = "eco.call"() {callee = @Elm_Kernel_Probe_null} : () -> !eco.value
      %v = "eco.call"() {callee = @Elm_Kernel_Probe_var} : () -> !eco.value
      %h = "eco.call"(%c3) {callee = @Eco_Kernel_FNV_hashed_Int} : (i64) -> !eco.value
      %e = "eco.call"(%h) {callee = @Elm_Kernel_Basics_identity} : (!eco.value) -> !eco.value
      %f1 = arith.constant 1.5 : f64
      %v2 = "eco.call"(%f1, %f1) {callee = @Elm_Kernel_MJS_v2} : (f64, f64) -> !eco.value
      %gx = "eco.call"(%v2) {callee = @Elm_Kernel_MJS_v3getX} : (!eco.value) -> f64
      %sh = "eco.call"(%v2, %v2, %v2) {callee = @Elm_Kernel_WebGL_shader} : (!eco.value, !eco.value, !eco.value) -> !eco.value
      %tl = "eco.call"(%c3, %c3, %c3, %c3, %sh, %sh) {callee = @Elm_Kernel_Texture_load} : (i64, i64, i64, i64, !eco.value, !eco.value) -> !eco.value
      %hj = "eco.call"(%tl) {callee = @Elm_Kernel_HtmlAsJson_toJson} : (!eco.value) -> !eco.value
      %md = "eco.call"(%hj, %hj, %hj) {callee = @Elm_Kernel_Markdown_toHtml} : (!eco.value, !eco.value, !eco.value) -> !eco.value
      %bs = "eco.call"(%c3, %md) {callee = @Elm_Kernel_Benchmark_sample} : (i64, !eco.value) -> !eco.value
      %clo = "eco.papCreate"() {_result_kind = 1 : i8, function = @Eco_Kernel_Bitmap_index, arity = 2 : i64, num_captured = 0 : i64, slot_kinds = array<i8>} : () -> !eco.value
      %i = "eco.call"(%c3, %c3) {callee = @Eco_Kernel_Bitmap_index} : (i64, i64) -> i64
      eco.yield %i : i64
    }
    eco.dbg %r : i64
    return %r : i64
  }
}
