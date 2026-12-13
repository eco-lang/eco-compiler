package eco.kernel.io.proc;

import eco.kernel.platform.KSlot;
import eco.kernel.io.stream.Streams;
import eco.kernel.platform.ElmProcess;
import eco.kernel.platform.EventLoop;
import eco.kernel.platform.Manager;
import eco.kernel.platform.Router;
import eco.kernel.platform.Task;
import eco.runtime.Closure;
import eco.runtime.Custom;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Shapes;
import eco.runtime.Tuple3;
import java.io.IOException;
import java.util.List;

/**
 * The {@code ChildProcess} effect manager: a port of
 * system-kernel-cpp/src/eco-system/ChildProcess/ChildProcessManager.cpp. Its one command is
 * {@code Spawn spec onInit onExit} (constructor 0), the spec being {@code ( ( program, args ),
 * ( ( shellKind, customShell ), ( inheritCwd, cwd ) ), ( ( envMode, pairs ), runDurationMs, connection ) )};
 * no subscriptions. Each command, in the gather order the platform hands over (PORT_005: the eco/system
 * managers take that order as it is), is carried out in five steps ({@code handleSpawn}): start the child
 * (an External connection's pipes become three streams; the job holds the program unless Detached);
 * spawn the Elm process standing for the child; drain, so it parks; send {@code onInit ( process,
 * Maybe ( stdin, stdout, stderr ) )} and drain; when the start failed, send {@code onExit ( -errno, 0 )}.
 * The child's end resumes its process, sends {@code onExit ( exitCode, signal )} and releases the hold
 * ({@link ChildJobs}). Connections: 0 Integrated (the program's stdio), 1 External (pipes), 2 Ignored
 * (null device), 3 Detached (null device, a new session, no hold). Eco thread only.
 */
public final class ChildProcessManager implements Manager {
    /** The home string of {@code ChildProcess}'s commands. */
    public static final String HOME = "ChildProcess";

    static final long CONN_INTEGRATED = 0, CONN_EXTERNAL = 1, CONN_IGNORED = 2, CONN_DETACHED = 3;

    @Override
    public Task onEffects(Router router, List<Object> cmds, List<Object> subs, Object state) {
        for (Object cmd : cmds) {
            if (cmd instanceof Custom c && c.tag() == 0) {
                Tuple3 spec = (Tuple3) c.get(0);
                SpawnSpec s = new SpawnSpec();
                s.decodeProgram(spec.get(0));
                Object opts = spec.get(1);
                s.decodeShell(((eco.runtime.Tuple2) opts).get(0));
                s.decodeCwd(((eco.runtime.Tuple2) opts).get(1));
                Tuple3 triple = (Tuple3) spec.get(2);
                s.decodeEnv(triple.get(0));
                long runMs = triple.getLong(1);
                long conn = triple.getLong(2);
                handleSpawn(router, s, runMs, conn, c.get(1), c.get(2));
            }
        }
        return Task.succeed(state);
    }

    private static Child.Stdio stdioFor(long conn) {
        if (conn == CONN_EXTERNAL) {
            return Child.Stdio.PIPES;
        }
        if (conn == CONN_IGNORED || conn == CONN_DETACHED) {
            return Child.Stdio.NULL;
        }
        return Child.Stdio.INHERIT;
    }

    /** {@code handleSpawn} (ChildProcessManager.cpp:136-245). */
    private static void handleSpawn(Router router, SpawnSpec spec, long runMs, long conn, Object onInit,
            Object onExit) {
        boolean detached = conn == CONN_DETACHED;
        boolean external = conn == CONN_EXTERNAL;
        // Step 1.
        Child ch = Child.spawn(spec, stdioFor(conn), detached);
        long[] ids = {0, 0, 0};
        long jobId = 0;
        if (ch.err == 0) {
            try {
                if (external) {
                    ids[0] = Streams.createSink(ch.stdin(), "pipe");
                    ids[1] = Streams.createSource(ch.stdout(), "pipe");
                    ids[2] = Streams.createSource(ch.stderr(), "pipe");
                }
                jobId = ChildJobs.insertSpawn(ch, router, onExit, !detached, runMs);
            } catch (IOException | RuntimeException e) {
                if (jobId == 0) {
                    ch.abandon();
                }
                try {
                    if (ids[0] != 0) {
                        Streams.discardWritable(ids[0]);
                    }
                    for (int k = 1; k < 3; k++) {
                        if (ids[k] != 0) {
                            Streams.discardReadable(ids[k]);
                        }
                    }
                } catch (RuntimeException ignored) {
                    // already failing
                }
                ch.closePipes();
                throw e instanceof RuntimeException r ? r : new IllegalStateException(e);
            }
        }
        // Step 2.
        ElmProcess proc = EventLoop.rawSpawn(ChildJobs.childBody(jobId));
        // Step 3.
        EventLoop.drain();
        // Step 4.
        Object streams = external
                ? Rt.custom(0, new Object[] {Shapes.tuple3JJJ(ids[0], ids[1], ids[2])})
                : Empty.INSTANCE;
        router.sendToApp(new KSlot().set(Rt.tuple2(proc, streams)).mapBy(onInit));
        EventLoop.drain();
        if (ch.err != 0) {
            // Step 5.
            router.sendToApp(new KSlot().set(Shapes.tuple2JJ(-ch.err, 0L)).mapBy(onExit));
            EventLoop.drain();
        }
    }

    /** {@code cmdMapEval}: applies {@code f} after both onInit and onExit. */
    @Override
    public boolean hasCmdMap() {
        return true;
    }

    @Override
    public Object cmdMap(Object f, Object cmd) {
        if (!(cmd instanceof Custom c) || c.tag() != 0) {
            return cmd;
        }
        Object onInit = c.get(1);
        Object onExit = c.get(2);
        return Rt.custom(0, new Object[] {
            c.get(0),
            KSlot.compose(f, onInit),
            KSlot.compose(f, onExit),
        });
    }
}
