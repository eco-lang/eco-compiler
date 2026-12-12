# JVM self-tests

Small `main` programs that test the Java runtime and kernel (no JUnit). Owners:
[sub-plan 03](../../plans/jvm-backend-03-runtime.md) (runtime) and
[sub-plan 06](../../plans/jvm-backend-06-kernel.md) (kernel); `Smoke.java` belongs to
[sub-plan 01](../../plans/jvm-backend-01-toolchain.md).

`cmake --build build --target jvm-selftest` compiles everything here against
`build/jvm/eco-runtime.jar` and runs every `.java` file as a self-test, except those in a
directory named `support/` (shared helpers). A self-test's package follows its directory
(`eco/runtime/FooTest.java` is `eco.runtime.FooTest`, with access to that package's
package-private members), and its `main` exits non-zero on failure. Tests run with `-ea`, `--enable-native-access=ALL-UNNAMED` and
`-Deco.jdk.feature=<JDK_FEATURE>`.

`hosts/` holds the port hosts of the JVM E2E runner (`test/scripts/run-jvm-e2e.js`,
[phase 2 sub-plan 03](../../plans/jvm-phase2-03-runner.md)): compiled with the self-tests but not
run; the runner attaches them to every test program with `-Deco.port.host=hosts.TestHosts`.
