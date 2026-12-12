// The toolchain smoke test (plans/jvm-backend-01-toolchain.md): prints the feature release of the
// JDK it runs on. jvm-selftest passes the pinned one as -Deco.jdk.feature (deps/versions.env
// JDK_FEATURE), and the test fails unless the two agree, so the target proves the pinned JDK, not
// some other java, compiled and ran it.
public final class Smoke {
    private Smoke() {}

    public static void main(String[] args) {
        int feature = Runtime.version().feature();
        System.out.println("Runtime.version().feature() = " + feature);
        String expected = System.getProperty("eco.jdk.feature");
        if (expected != null && Integer.parseInt(expected) != feature) {
            System.err.println("Smoke: expected Java " + expected + ", running on Java " + feature);
            System.exit(1);
        }
    }
}
