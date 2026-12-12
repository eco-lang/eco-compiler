package eco.kernel.eco;

import eco.kernel.io.proc.ChildJobs;
import eco.kernel.io.proc.ChildProcessManager;
import eco.kernel.io.proc.SpawnSpec;
import eco.runtime.Shapes;
import eco.runtime.Tuple2;

/**
 * The {@code Eco.Kernel.ChildProcess} kernel (eco/system): a port of
 * system-kernel-cpp/src/eco-system/ChildProcess/ChildProcessExports.cpp. {@code run} is the only kernel;
 * {@code spawn} is a command of the {@code ChildProcess} effect manager ({@link ChildProcessManager}),
 * which this class's static initialiser provides to {@link Managers}. Children are started without
 * {@code fork} (SYS_007): {@code posix_spawn} through {@code eco.kernel.io.Posix} when native access is
 * granted, else {@link ProcessBuilder} (see {@code eco.kernel.io.proc.Child} for the differences).
 */
public final class ChildProcess {
    private ChildProcess() {}

    static {
        Managers.provide(ChildProcessManager.HOME, ChildProcessManager::new);
    }

    /**
     * {@code run : String -> List String -> ( Int, String ) -> ( Bool, String ) -> ( Int, List ( String,
     * String ) ) -> ( Int, Int ) -> Task ( Int, String, ( Int, Bytes, Bytes ) ) ( Bytes, Bytes )}: runs one
     * child each time the Task runs ({@link ChildJobs#run}); {@code limits} is {@code ( maxBytes,
     * runDurationMs )}.
     */
    public static Object run(Object program, Object args, Object shell, Object cwd, Object env, Object limits) {
        SpawnSpec spec = new SpawnSpec();
        spec.decodeProgram(Shapes.tuple2(program, args));
        spec.decodeShell(shell);
        spec.decodeCwd(cwd);
        spec.decodeEnv(env);
        Tuple2 lim = (Tuple2) limits;
        long maxBytes = lim.getLong(0);
        long runMs = lim.getLong(1);
        return ChildJobs.run(spec, maxBytes, runMs);
    }
}
