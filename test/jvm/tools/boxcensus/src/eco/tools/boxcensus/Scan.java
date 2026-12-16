package eco.tools.boxcensus;

import java.io.IOException;
import java.io.InputStream;
import java.io.PrintWriter;
import java.lang.classfile.ClassFile;
import java.lang.classfile.ClassModel;
import java.lang.classfile.CodeElement;
import java.lang.classfile.MethodModel;
import java.lang.classfile.instruction.InvokeInstruction;
import java.lang.classfile.instruction.LineNumber;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Enumeration;
import java.util.List;
import java.util.Map;
import java.util.TreeMap;
import java.util.jar.JarEntry;
import java.util.jar.JarFile;
import java.util.stream.Stream;

/**
 * The static box scan of compiled Java code (test/scripts/check-jvm-kernel-boxing.sh): every box site
 * ({@link Rules#boxKind}) in the classes of a jar or a classes directory whose name starts with one of
 * the prefixes, with the cause the agent would give it ({@link Rules#cause}) and, with an allow-list,
 * the entry allowing it. A report, not a gate: it lists what the later sub-plans remove.
 *
 * <p>{@code java -cp eco-box-census.jar eco.tools.boxcensus.Scan [--prefix p1,p2] [--allow FILE[#section]]
 * [--tsv OUT] JAR|DIR...}; prints a per-class and per-cause summary; exit 0 (2 on a usage error).
 */
public final class Scan {
    private Scan() {}

    public static void main(String[] args) throws IOException {
        List<String> prefixes = List.of("eco/kernel/", "eco/runtime/");
        AllowList allow = AllowList.none();
        String tsv = null;
        List<String> inputs = new ArrayList<>();
        for (int i = 0; i < args.length; i++) {
            switch (args[i]) {
                case "--prefix" -> prefixes = List.of(args[++i].split(","));
                case "--allow" -> allow = AllowList.load(args[++i]);
                case "--tsv" -> tsv = args[++i];
                default -> inputs.add(args[i]);
            }
        }
        if (inputs.isEmpty()) {
            System.err.println("usage: Scan [--prefix p1,p2] [--allow FILE[#section]] [--tsv OUT] JAR|DIR...");
            System.exit(2);
        }
        List<String> rows = new ArrayList<>();
        Map<String, int[]> byClass = new TreeMap<>();
        Map<String, int[]> byCause = new TreeMap<>();
        int[] total = new int[2];
        for (String in : inputs) {
            for (Map.Entry<String, byte[]> c : classes(Path.of(in))) {
                String name = c.getKey();
                if (prefixes.stream().noneMatch(name::startsWith) || name.startsWith("eco/tools/")) {
                    continue;
                }
                scanClass(name, c.getValue(), allow, rows, byClass, byCause, total);
            }
        }
        if (tsv != null) {
            List<String> all = new ArrayList<>();
            all.add("class\tmethod\tline\ttarget\tkind\tcause\tallowed");
            all.addAll(rows);
            Files.write(Path.of(tsv), all, StandardCharsets.UTF_8);
        }
        PrintWriter out = new PrintWriter(System.out, true, StandardCharsets.UTF_8);
        out.println("Box sites in " + String.join(", ", inputs) + " (classes " + String.join(", ", prefixes) + "): "
                + total[0] + " sites, " + total[1] + " allow-listed");
        out.println("\nBy cause (sites, allow-listed):");
        byCause.entrySet().stream().sorted((a, b) -> b.getValue()[0] - a.getValue()[0])
                .forEach(e -> out.printf("  %6d %6d  %s%n", e.getValue()[0], e.getValue()[1], e.getKey()));
        out.println("\nBy class (sites, allow-listed):");
        byClass.entrySet().stream().sorted((a, b) -> b.getValue()[0] - a.getValue()[0])
                .forEach(e -> out.printf("  %6d %6d  %s%n", e.getValue()[0], e.getValue()[1], e.getKey()));
        if (tsv != null) {
            out.println("\nSites: " + tsv);
        }
    }

    static void scanClass(String name, byte[] bytes, AllowList allow, List<String> rows, Map<String, int[]> byClass,
                          Map<String, int[]> byCause, int[] total) {
        ClassModel cm = ClassFile.of().parse(bytes);
        boolean[] alloc = new boolean[1];
        for (MethodModel mm : cm.methods()) {
            if (mm.code().isEmpty()) {
                continue;
            }
            String m = mm.methodName().stringValue();
            if (Rules.exempt(name, m)) {
                continue;
            }
            List<CodeElement> els = mm.code().get().elementList();
            int line = 0;
            for (int i = 0; i < els.size(); i++) {
                if (els.get(i) instanceof LineNumber ln) {
                    line = ln.line();
                    continue;
                }
                if (!(els.get(i) instanceof InvokeInstruction inv)) {
                    continue;
                }
                int kind = Rules.boxKind(inv, alloc);
                if (kind < 0) {
                    continue;
                }
                String cause = Rules.cause(name, m, els, i);
                String by = allow.allows(cause, name, m);
                String o = inv.owner().asInternalName();
                rows.add(String.join("\t", name.replace('/', '.'), m, String.valueOf(line),
                        o.substring(o.lastIndexOf('/') + 1) + "." + inv.name().stringValue(), Rules.KIND_NAMES[kind], cause,
                        by == null ? "" : by));
                int a = by == null ? 0 : 1;
                int[] bc = byClass.computeIfAbsent(name.replace('/', '.'), k -> new int[2]);
                bc[0]++;
                bc[1] += a;
                int[] bu = byCause.computeIfAbsent(cause, k -> new int[2]);
                bu[0]++;
                bu[1] += a;
                total[0]++;
                total[1] += a;
            }
        }
    }

    static List<Map.Entry<String, byte[]>> classes(Path in) throws IOException {
        List<Map.Entry<String, byte[]>> out = new ArrayList<>();
        if (Files.isDirectory(in)) {
            try (Stream<Path> s = Files.walk(in)) {
                for (Path p : (Iterable<Path>) s.filter(x -> x.toString().endsWith(".class")).sorted()::iterator) {
                    String rel = in.relativize(p).toString().replace('\\', '/');
                    out.add(Map.entry(rel.substring(0, rel.length() - 6), Files.readAllBytes(p)));
                }
            }
            return out;
        }
        try (JarFile jf = new JarFile(in.toFile())) {
            Enumeration<JarEntry> es = jf.entries();
            while (es.hasMoreElements()) {
                JarEntry e = es.nextElement();
                if (!e.getName().endsWith(".class")) {
                    continue;
                }
                try (InputStream is = jf.getInputStream(e)) {
                    out.add(Map.entry(e.getName().substring(0, e.getName().length() - 6), is.readAllBytes()));
                }
            }
        }
        out.sort(Map.Entry.comparingByKey());
        return out;
    }
}
