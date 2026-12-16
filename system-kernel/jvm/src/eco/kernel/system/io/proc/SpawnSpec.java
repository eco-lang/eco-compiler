package eco.kernel.system.io.proc;

import eco.kernel.system.io.Args;
import eco.runtime.Cons;
import eco.runtime.Rt;
import eco.runtime.Tuple2;
import java.util.ArrayList;
import java.util.List;

/**
 * A child to start, as plain data (runtime/src/platform/Spawn.hpp {@code SpawnSpec}): the program and its
 * arguments, the shell ({@link #SHELL_NONE} runs the program directly, looked up on PATH; a shell joins
 * program and arguments with single spaces, unquoted, and runs {@code /bin/sh -c <line>} or
 * {@code <customShell> -c <line>}), the working directory (the parent's, or {@link #cwd}) and the
 * environment (inherit, merge the pairs over the parent's, or the pairs alone). The decoders copy the
 * Elm tuples the ChildProcess kernel and manager receive (ChildProcess.cpp:63-105). Eco thread for the
 * decoders; the record itself is immutable data any thread may read.
 */
public final class SpawnSpec {
    public static final int SHELL_NONE = 0, SHELL_DEFAULT = 1, SHELL_CUSTOM = 2;
    public static final int ENV_INHERIT = 0, ENV_MERGE = 1, ENV_REPLACE = 2;

    public String program = "";
    public List<String> args = new ArrayList<>();
    public int shellKind = SHELL_DEFAULT;
    public String customShell = "";
    public boolean inheritCwd = true;
    public String cwd = "";
    public int envMode = ENV_INHERIT;
    public List<String[]> env = new ArrayList<>();

    private static long intOf(Object v) {
        return (Long) v;
    }

    /** {@code decodeProgram}: {@code ( String, List String )}. */
    public void decodeProgram(Object progTuple) {
        Tuple2 t = (Tuple2) progTuple;
        program = Rt.str(t.get(0));
        args = new ArrayList<>();
        for (Object c = t.get(1); c instanceof Cons cell; c = cell.tail()) {
            args.add(Rt.str(cell.head()));
        }
    }

    /** {@code decodeShell}: {@code ( Int, String )}. */
    public void decodeShell(Object shellTuple) {
        Tuple2 t = (Tuple2) shellTuple;
        shellKind = (int) Args.i(t, 0);
        customShell = Rt.str(t.get(1));
    }

    /** {@code decodeCwd}: {@code ( Bool, String )}. */
    public void decodeCwd(Object cwdTuple) {
        Tuple2 t = (Tuple2) cwdTuple;
        inheritCwd = t.get(0) == Boolean.TRUE;
        cwd = Rt.str(t.get(1));
    }

    /** {@code decodeEnv}: {@code ( Int, List ( String, String ) )}. */
    public void decodeEnv(Object envTuple) {
        Tuple2 t = (Tuple2) envTuple;
        envMode = (int) Args.i(t, 0);
        env = new ArrayList<>();
        for (Object c = t.get(1); c instanceof Cons cell; c = cell.tail()) {
            Tuple2 kv = (Tuple2) cell.head();
            env.add(new String[] {Rt.str(kv.get(0)), Rt.str(kv.get(1))});
        }
    }

    /**
     * The child's environment as {@code K=V} strings ({@code buildEnv}, Spawn.cpp:428-452): the parent's
     * unless replaced, then each pair replacing the entry of the same name (case-sensitive) or appended;
     * a repeated name in the pairs replaces the earlier one.
     */
    List<String> buildEnv(List<String> parent) {
        List<String> out = new ArrayList<>();
        if (envMode != ENV_REPLACE) {
            out.addAll(parent);
        }
        if (envMode == ENV_INHERIT) {
            return out;
        }
        java.util.Map<String, Integer> index = new java.util.HashMap<>();
        for (int i = 0; i < out.size(); i++) {
            String e = out.get(i);
            int eq = e.indexOf('=');
            index.putIfAbsent(eq < 0 ? e : e.substring(0, eq), i);
        }
        for (String[] kv : env) {
            String s = kv[0] + "=" + kv[1];
            Integer at = index.get(kv[0]);
            if (at != null) {
                out.set(at, s);
            } else {
                index.put(kv[0], out.size());
                out.add(s);
            }
        }
        return out;
    }

    /**
     * The argv on POSIX ({@code spawnChild}, Spawn.cpp:483-503): the program and its arguments, or the shell
     * file, {@code -c} and the line. A file name without a slash is looked up on the parent's PATH, by the
     * JDK as by {@code posix_spawnp}; the default shell is the absolute {@code /bin/sh}, so it is not.
     */
    List<String> argv() {
        List<String> argv = new ArrayList<>();
        if (shellKind == SHELL_NONE) {
            argv.add(program);
            argv.addAll(args);
        } else {
            StringBuilder line = new StringBuilder(program);
            for (String a : args) {
                line.append(' ').append(a);
            }
            argv.add(shellKind == SHELL_CUSTOM && !customShell.isEmpty() ? customShell : "/bin/sh");
            argv.add("-c");
            argv.add(line.toString());
        }
        return argv;
    }

    /**
     * The argv on Windows ({@code spawnChild}, Spawn.cpp:205-232): the program and its arguments, or the
     * custom shell or {@code %ComSpec%} (else {@code cmd.exe}) with {@code /d /s /c} and the line inside one
     * pair of quotes, nothing escaped. JVM difference: the JDK quotes the other arguments by its own rules,
     * not Spawn.cpp's {@code appendQuoted}; an argument already in quotes it leaves as it is.
     */
    List<String> argvWindows() {
        List<String> argv = new ArrayList<>();
        if (shellKind == SHELL_NONE) {
            argv.add(program);
            argv.addAll(args);
            return argv;
        }
        StringBuilder line = new StringBuilder(program);
        for (String a : args) {
            line.append(' ').append(a);
        }
        String shell = customShell;
        if (shellKind != SHELL_CUSTOM || shell.isEmpty()) {
            String comspec = System.getenv("ComSpec");
            shell = comspec != null && !comspec.isEmpty() ? comspec : "cmd.exe";
        }
        argv.add(shell);
        argv.add("/d");
        argv.add("/s");
        argv.add("/c");
        argv.add("\"" + line + "\"");
        return argv;
    }
}
