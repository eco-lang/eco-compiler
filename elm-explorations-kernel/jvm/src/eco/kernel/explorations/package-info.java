/**
 * The JVM kernels of the elm-explorations packages, one subpackage per package: {@code linearalgebra}
 * (MJS), {@code webgl} (WebGL, Texture), {@code test} (Test, HtmlAsJson), {@code markdown} (Markdown)
 * and {@code benchmark} (Benchmark). Each class {@code <Module>} ports the C++ kernels of
 * elm-explorations-kernel/src/&lt;pkg&gt;/&lt;Module&gt;Exports.cpp, not the JS.
 *
 * <p>runtime/src/codegen/jvm/JvmSymbols.cpp binds {@code Elm_Kernel_<Module>_*} of a module listed in an
 * explorations row of {@code kernelBindingRules()} to {@code eco.kernel.explorations.<pkg>.<Module>}; every
 * other {@code Elm_Kernel_} module binds to {@code eco.kernel.elm.<Module>}. See elm-explorations-kernel/README.md.
 */
package eco.kernel.explorations;
