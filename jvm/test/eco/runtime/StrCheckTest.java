package eco.runtime;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import runtime.support.T;

/**
 * The String check mode ({@link StrCheck}, sub-plan 02 step B; H8 step 4): off by default, where a
 * {@code java.lang.String} consumed as an Elm String still fails loudly (a Violation, no record);
 * {@code =true} fails at the first {@code java.lang.String} used as an Elm value; {@code =log} records each
 * distinct (text, site) once, to {@code -Deco.strings.check.file}, as a JSON string and frames.
 * The modes are read once per JVM, so each runs eco.runtime.support.StrCheckProbe in a child JVM.
 */
public final class StrCheckTest {
    private StrCheckTest() {}

    record Out(int code, String text) {}

    static Out child(String... props) throws Exception {
        List<String> cmd = new ArrayList<>();
        cmd.add(ProcessHandle.current().info().command().orElse("java"));
        cmd.add("-cp");
        cmd.add(System.getProperty("java.class.path"));
        cmd.addAll(List.of(props));
        cmd.add("eco.runtime.support.StrCheckProbe");
        Process p = new ProcessBuilder(cmd).redirectErrorStream(true).start();
        String text = new String(p.getInputStream().readAllBytes(), StandardCharsets.UTF_8);
        return new Out(p.waitFor(), text);
    }

    public static void main(String[] args) throws Exception {
        T t = T.start("StrCheckTest");
        t.eq("mode parse: absent", 0, StrCheck.mode(null));
        t.eq("mode parse: false", 0, StrCheck.mode("false"));
        t.eq("mode parse: true", 1, StrCheck.mode("true"));
        t.eq("mode parse: throw", 1, StrCheck.mode("throw"));
        t.eq("mode parse: log", 2, StrCheck.mode("log"));
        t.eq("json escape", "\"a\\\"\\\\\\u00e9\\u000a\"", StrCheck.json("a\"\\é\n"));

        Out off = child();
        t.eq("off: exit", 0, off.code());
        t.ok("off: runs through", off.text().contains("mode 0") && off.text().contains("done"));
        t.ok("off: a stray String still fails loudly", off.text().split("caught", -1).length == 3);
        t.ok("off: no record", !off.text().contains("eco.strings.check:"));

        Out thr = child("-Deco.strings.check=true");
        t.ok("throw: exits non-zero", thr.code() != 0);
        t.ok("throw: stops at the first", !thr.text().contains("done"));
        t.ok("throw: the record names the text", thr.text().contains("eco.strings.check: \"probe \\u00e9\\\"\""));
        t.ok("throw: a Violation", thr.text().contains("StrCheck$Violation"));
        t.ok("throw: the frame is Rt.str's caller", thr.text().contains("eco.runtime.support.StrCheckProbe.main"));

        Path file = Files.createTempFile("strcheck", ".log");
        try {
            Out log = child("-Deco.strings.check=log", "-Deco.strings.check.file=" + file);
            t.eq("log: exit", 0, log.code());
            t.ok("log: runs through", log.text().contains("done"));
            t.ok("log: the stray String fails after its record", log.text().split("caught", -1).length == 3);
            List<String> lines = Files.readAllLines(file, StandardCharsets.UTF_8);
            t.eq("log: two distinct records", 2, lines.size());
            t.ok("log: Rt.str record", lines.size() > 0 && lines.get(0).startsWith("eco.strings.check: \"probe \\u00e9\\\"\"\t")
                    && lines.get(0).contains("eco.runtime.Rt.str"));
            t.ok("log: list cell record", lines.size() > 1 && lines.get(1).startsWith("eco.strings.check: \"cell\"\t")
                    && lines.get(1).contains("eco.runtime.Shapes.cons"));
        } finally {
            Files.deleteIfExists(file);
        }
        t.done();
    }
}
