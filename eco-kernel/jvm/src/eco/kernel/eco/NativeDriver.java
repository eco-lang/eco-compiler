package eco.kernel.eco;

import eco.kernel.elm.bytes.ElmBytes;
import eco.runtime.platform.Task;
import eco.runtime.platform.Tasks;
import eco.runtime.Empty;
import eco.runtime.Rt;
import java.io.File;
import java.io.IOException;
import java.net.URISyntaxException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;

/**
 * eco/kernel's {@code Eco.NativeDriver} on the JVM host (E9; eco-kernel/src/eco-kernel/NativeDriver.cpp,
 * runtime/src/codegen/EcoNativeAPI.h).
 *
 * <p>Natively {@code lowerAndLink}/{@code lowerAndLinkBytes} lower eco MLIR to a native binary in process, and a
 * binary without the driver links stubs returning -1, so the Task fails with
 * {@code "Eco.NativeDriver.lowerAndLink: lowering/linking failed (rc=-1)"}. A JVM-hosted compiler cannot
 * produce native output (E9: out of scope), so both fail at once with that native stub text followed by
 * {@code ": native output is not available on the JVM host"}. {@code lowerAndLinkBytes} of empty Bytes
 * fails first with the native {@code "Eco.NativeDriver.lowerAndLinkBytes: the MLIR is empty"}.
 *
 * <p>{@link #lowerToJar} is the JVM host's {@code .jar} output (plans/jvm-phase2-08-driver.md, RD §2.3c): the Elm
 * side is {@code Eco.NativeDriver.lowerToJar : String -> String -> String -> Task String ()} (mlirPath, jarPath,
 * rootModule; eco-kernel/src/Eco/NativeDriver.elm), kernel symbol
 * {@code Eco_Kernel_NativeDriver_lowerToJar(!eco.value, !eco.value, !eco.value) -> !eco.value}. It runs
 * {@code eco-jvmc <mlir> -o <jar> --bundle-runtime <eco-runtime.jar>} as a subprocess on a service thread, with the
 * lookup every host shares (the JavaScript twin eco-kernel/src/Eco/Kernel/NativeDriver.js, and the unified
 * {@code eco}'s runtime/src/codegen/jvm/EcoJvmNativeAPI.cpp for the runtime jar):
 * <ul>
 *   <li>eco-jvmc ({@link #findJvmc}): the environment variable {@code ECO_JVMC}; then next to the running jar
 *       ({@code <dir>/eco-jvmc}, {@code <dir>/../bin/eco-jvmc}, {@code <dir>/../runtime/src/codegen/jvm/eco-jvmc}
 *       for a jar under the build tree's {@code build/<x>/}); then {@code eco-jvmc} on {@code PATH};</li>
 *   <li>the runtime jar ({@link #findRuntimeJar}): {@code ECO_JVM_RUNTIME_JAR}; {@code $ECO_RUNTIME_DIR/jvm/eco-runtime.jar};
 *       beside eco-jvmc in an installation ({@code <bin>/../lib/eco-runtime/jvm/eco-runtime.jar}); the build
 *       tree's ({@code <eco-jvmc dir>/../../../../jvm/eco-runtime.jar}).</li>
 * </ul>
 * The Task succeeds with () on exit status 0 and otherwise fails with
 * {@code "Eco.NativeDriver.lowerToJar: <eco-jvmc's stderr>"} (or {@code "... eco-jvmc failed (rc=N)"} when it wrote
 * nothing); without an eco-jvmc it fails with {@code "Eco.NativeDriver.lowerToJar: eco-jvmc not found (set ECO_JVMC)"}
 * and without a runtime jar with
 * {@code "Eco.NativeDriver.lowerToJar: eco-jvmc: eco-runtime.jar not found[ at <path>] (set ECO_JVM_RUNTIME_JAR)"},
 * the texts of the other hosts. The root module is not passed to eco-jvmc (the main class stays
 * {@code eco.program.Main}).
 *
 * <p>The three entries of {@code eco run} (plans/eco-run-jit-09-cli.md) behave as in the JavaScript {@code eco}
 * (eco-kernel/src/Eco/Kernel/NativeDriver.js): a JVM-hosted compiler cannot start eco-run, so {@link #runJit}
 * fails naming the MLIR file it was given and {@code eco run} stops with CANNOT RUN after writing it;
 * {@link #processId} succeeds with this process's id, which names the hand-off file; {@link #runSupported}
 * succeeds.
 */
public final class NativeDriver {
    private NativeDriver() {}

    static final String UNAVAILABLE = ": native output is not available on the JVM host";

    /** {@code Eco_Kernel_NativeDriver_lowerAndLink opt split par mlirPath outputPath rootModule}. */
    public static Object lowerAndLink(long optLevel, long splitCodegen, long parallelOpt, Object mlirPath,
            Object outputPath, Object rootModule) {
        return Tasks.sync(() -> Task.fail(Rt.fromJavaString(
                "Eco.NativeDriver.lowerAndLink: lowering/linking failed (rc=-1)" + UNAVAILABLE)));
    }

    /** {@code Eco_Kernel_NativeDriver_lowerAndLinkBytes bytes outputPath}. */
    public static Object lowerAndLinkBytes(Object bytes, Object outputPath) {
        return Tasks.sync(() -> {
            if (ElmBytes.width(bytes) == 0) {
                return Task.fail(Rt.fromJavaString("Eco.NativeDriver.lowerAndLinkBytes: the MLIR is empty"));
            }
            return Task.fail(Rt.fromJavaString("Eco.NativeDriver.lowerAndLinkBytes: lowering/linking failed (rc=-1)" + UNAVAILABLE));
        });
    }

    /** {@code Eco_Kernel_NativeDriver_lowerToJar mlirPath jarPath rootModule : Task String ()}. */
    public static Object lowerToJar(Object mlirPath, Object jarPath, Object rootModule) {
        String mlir = Rt.str(mlirPath);
        String jar = Rt.str(jarPath);
        return Tasks.blocking(() -> runJvmc(mlir, jar),
                failure -> failure == null ? Task.succeed(Empty.INSTANCE) : Task.fail(Rt.fromJavaString(failure)),
                e -> Task.fail(Rt.fromJavaString("Eco.NativeDriver.lowerToJar: " + e)));
    }

    /**
     * {@code Eco_Kernel_NativeDriver_runJit optLevel mlirPath programName cacheDir guestArgs : Task String ()}:
     * fails at once, naming the MLIR file.
     */
    public static Object runJit(long optLevel, Object mlirPath, Object programName, Object cacheDir,
            Object guestArgs) {
        String mlir = Rt.str(mlirPath);
        return Tasks.sync(() -> Task.fail(Rt.fromJavaString(
                "Eco.NativeDriver.runJit is not available on the JVM host; the program's MLIR is at " + mlir)));
    }

    /** {@code Eco_Kernel_NativeDriver_processId : Task Never Int}: this process's id. */
    public static Object processId() {
        return Tasks.sync(() -> Task.succeedJ(ProcessHandle.current().pid()));
    }

    /** {@code Eco_Kernel_NativeDriver_runSupported : Task String ()}: succeeds on every platform. */
    public static Object runSupported() {
        return Tasks.sync(() -> Task.succeed(Empty.INSTANCE));
    }

    /** Runs eco-jvmc; returns null on success, else the failure message. Service thread. */
    static String runJvmc(String mlir, String jar) throws IOException, InterruptedException {
        String jvmc = findJvmc();
        if (jvmc == null) {
            return "Eco.NativeDriver.lowerToJar: eco-jvmc not found (set ECO_JVMC)";
        }
        String runtime = findRuntimeJar(jvmc);
        if (runtime == null || !Files.isRegularFile(Path.of(runtime))) {
            return "Eco.NativeDriver.lowerToJar: eco-jvmc: eco-runtime.jar not found"
                    + (runtime == null ? "" : " at " + runtime) + " (set ECO_JVM_RUNTIME_JAR)";
        }
        Process p = new ProcessBuilder(jvmcArguments(jvmc, mlir, jar, runtime))
                .redirectInput(ProcessBuilder.Redirect.from(eco.kernel.system.io.proc.Child.nullDevice()))
                .redirectOutput(ProcessBuilder.Redirect.DISCARD)
                .redirectError(ProcessBuilder.Redirect.PIPE)
                .start();
        byte[] err;
        try {
            err = p.getErrorStream().readAllBytes();
            int rc = p.waitFor();
            String text = new String(err, StandardCharsets.UTF_8);
            if (rc == 0) {
                // Lowering warnings pass through, as from the subprocess on the other hosts.
                java.lang.System.err.print(text);
                return null;
            }
            text = text.strip();
            return "Eco.NativeDriver.lowerToJar: " + (text.isEmpty() ? "eco-jvmc failed (rc=" + rc + ")" : text);
        } finally {
            p.destroy();
        }
    }

    /** The eco-jvmc command line: {@code jvmc mlir -o jar --bundle-runtime runtime}. */
    static List<String> jvmcArguments(String jvmc, String mlir, String jar, String runtime) {
        return new ArrayList<>(List.of(jvmc, mlir, "-o", jar, "--bundle-runtime", runtime));
    }

    /** Locates the runtime jar as the class comment says, or returns null. */
    static String findRuntimeJar(String jvmc) {
        String env = java.lang.System.getenv("ECO_JVM_RUNTIME_JAR");
        if (env != null && !env.isEmpty()) {
            return env;
        }
        String dir = java.lang.System.getenv("ECO_RUNTIME_DIR");
        if (dir != null && !dir.isEmpty()) {
            return Path.of(dir, "jvm", "eco-runtime.jar").toString();
        }
        Path bin = Path.of(jvmc).toAbsolutePath().getParent();
        if (bin != null) {
            for (String rel : new String[] {"../lib/eco-runtime/jvm/eco-runtime.jar", "../../../../jvm/eco-runtime.jar"}) {
                Path c = bin.resolve(rel).normalize();
                if (Files.isRegularFile(c)) {
                    return c.toString();
                }
            }
        }
        return null;
    }

    /** Locates eco-jvmc as the class comment says, or returns null. */
    static String findJvmc() {
        String env = java.lang.System.getenv("ECO_JVMC");
        if (env != null && !env.isEmpty()) {
            return env;
        }
        Path dir = runningJarDir();
        if (dir != null) {
            for (String rel : new String[] {"eco-jvmc", "../bin/eco-jvmc", "../runtime/src/codegen/jvm/eco-jvmc"}) {
                Path c = dir.resolve(rel).normalize();
                if (Files.isRegularFile(c) && Files.isExecutable(c)) {
                    return c.toString();
                }
            }
        }
        String path = java.lang.System.getenv("PATH");
        if (path != null) {
            for (String d : path.split(File.pathSeparator)) {
                if (d.isEmpty()) {
                    continue;
                }
                Path c = Path.of(d, "eco-jvmc");
                if (Files.isRegularFile(c) && Files.isExecutable(c)) {
                    return c.toString();
                }
            }
        }
        return null;
    }

    /** The directory of the jar this class was loaded from, or null when it was not loaded from a jar file. */
    static Path runningJarDir() {
        try {
            var src = NativeDriver.class.getProtectionDomain().getCodeSource();
            if (src == null) {
                return null;
            }
            Path p = Path.of(src.getLocation().toURI());
            return Files.isRegularFile(p) ? p.toAbsolutePath().getParent() : null;
        } catch (URISyntaxException | RuntimeException e) {
            return null;
        }
    }
}
