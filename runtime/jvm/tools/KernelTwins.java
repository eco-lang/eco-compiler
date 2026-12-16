// KernelTwins: writes the kernel-twin table of an eco runtime jar (design_docs/jvm-backend/closures-and-calls.md §14).
//
//   java runtime/jvm/tools/KernelTwins.java <eco-runtime.jar> <out.tsv>
//
// A twin of the public static kernel method m is the public static method `m$<P>_<R>` of the same class,
// letters O (Ljava/lang/Object;), J (long), D (double), C (int, a Char code point) for every parameter
// and the result. Scans every class under eco/kernel/ in the jar (other entries, e.g. an existing
// META-INF/eco/kernel-twins.tsv, are ignored) with the ClassFile API, checks each twin against its
// original (exactly one public static overload of the same arity; each differing position O in the
// original and J/D/C in the twin; at least one differs; the name's letters are the twin's descriptor),
// and writes one line per twin, sorted: owner, name, descriptor, twin name, twin descriptor. A broken
// twin is reported on stderr and the exit status is 1 with nothing written. Deterministic: the output
// depends only on the classes.
import java.io.IOException;
import java.lang.classfile.ClassFile;
import java.lang.classfile.ClassModel;
import java.lang.classfile.MethodModel;
import java.lang.reflect.AccessFlag;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Enumeration;
import java.util.List;
import java.util.TreeMap;
import java.util.jar.JarEntry;
import java.util.jar.JarFile;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

public final class KernelTwins {
    private static final Pattern TWIN = Pattern.compile("^([A-Za-z_][A-Za-z0-9_]*)\\$([OJDC]*)_([OJDC])$");
    private static final String HEADER = "# eco kernel twins v1: owner name descriptor twin_name twin_descriptor";

    private record M(String name, String desc) {}

    public static void main(String[] args) throws IOException {
        if (args.length != 2) {
            System.err.println("usage: java KernelTwins.java <eco-runtime.jar> <out.tsv>");
            System.exit(2);
        }
        TreeMap<String, String> lines = new TreeMap<>();
        List<String> errors = new ArrayList<>();
        try (JarFile jar = new JarFile(args[0])) {
            Enumeration<JarEntry> en = jar.entries();
            while (en.hasMoreElements()) {
                JarEntry e = en.nextElement();
                String n = e.getName();
                if (!n.startsWith("eco/kernel/") || !n.endsWith(".class")) {
                    continue;
                }
                ClassModel cm = ClassFile.of().parse(jar.getInputStream(e).readAllBytes());
                scan(cm, lines, errors);
            }
        }
        if (!errors.isEmpty()) {
            for (String err : errors) {
                System.err.println("KernelTwins: " + err);
            }
            System.exit(1);
        }
        StringBuilder out = new StringBuilder(HEADER).append('\n');
        for (String l : lines.values()) {
            out.append(l).append('\n');
        }
        Path p = Path.of(args[1]);
        if (p.getParent() != null) {
            Files.createDirectories(p.getParent());
        }
        byte[] bytes = out.toString().getBytes(StandardCharsets.UTF_8);
        if (!Files.exists(p) || !java.util.Arrays.equals(Files.readAllBytes(p), bytes)) {
            Files.write(p, bytes);
        }
    }

    private static void scan(ClassModel cm, TreeMap<String, String> lines, List<String> errors) {
        String owner = cm.thisClass().asInternalName();
        List<M> statics = new ArrayList<>();
        for (MethodModel mm : cm.methods()) {
            if (mm.flags().has(AccessFlag.PUBLIC) && mm.flags().has(AccessFlag.STATIC)) {
                statics.add(new M(mm.methodName().stringValue(), mm.methodType().stringValue()));
            }
        }
        for (M t : statics) {
            Matcher m = TWIN.matcher(t.name);
            if (!m.matches()) {
                if (t.name.contains("$") && !t.name.startsWith("lambda$")) {
                    errors.add(owner + "." + t.name + t.desc + ": a public static name with '$' that is not a twin name");
                }
                continue;
            }
            String base = m.group(1);
            String params = m.group(2);
            String result = m.group(3);
            String where = owner + "." + t.name + t.desc;
            String letters = letters(t.desc);
            if (letters == null || !letters.equals(params + "_" + result)) {
                errors.add(where + ": the name's letters do not describe the descriptor");
                continue;
            }
            List<M> originals = new ArrayList<>();
            for (M o : statics) {
                String ol = o.name.equals(base) ? letters(o.desc) : null;
                if (ol != null && ol.indexOf('_') == params.length()) {
                    originals.add(o);
                }
            }
            if (originals.size() != 1) {
                errors.add(where + ": " + originals.size() + " public static originals " + base + " of " + params.length() + " parameters (need exactly one with O/J/D/C types)");
                continue;
            }
            M o = originals.get(0);
            String ol = letters(o.desc);
            int changed = 0;
            boolean bad = false;
            for (int i = 0; i < ol.length(); i++) {
                char a = ol.charAt(i);
                char b = letters.charAt(i);
                if (a == b) {
                    continue;
                }
                if (a != 'O' || b == 'O' || b == '_') {
                    bad = true;
                }
                changed++;
            }
            if (bad || changed == 0) {
                errors.add(where + ": not a twin of " + base + o.desc + " (a changed position must be O there and J/D/C here; at least one)");
                continue;
            }
            lines.put(owner + "\t" + base + "\t" + o.desc + "\t" + t.name,
                    owner + "\t" + base + "\t" + o.desc + "\t" + t.name + "\t" + t.desc);
        }
    }

    /** The O/J/D/C letters of a descriptor ("OJO_J"), or null when a type is not one of the four. */
    private static String letters(String desc) {
        StringBuilder sb = new StringBuilder();
        int i = 1;
        while (desc.charAt(i) != ')') {
            if (desc.startsWith("Ljava/lang/Object;", i)) {
                sb.append('O');
                i += "Ljava/lang/Object;".length();
                continue;
            }
            char c = letter(desc.charAt(i));
            if (c == 0) {
                return null;
            }
            sb.append(c);
            i++;
        }
        sb.append('_');
        String r = desc.substring(i + 1);
        if (r.equals("Ljava/lang/Object;")) {
            sb.append('O');
        } else if (r.length() == 1 && letter(r.charAt(0)) != 0) {
            sb.append(letter(r.charAt(0)));
        } else {
            return null;
        }
        return sb.toString();
    }

    private static char letter(char t) {
        return switch (t) {
            case 'J' -> 'J';
            case 'D' -> 'D';
            case 'I' -> 'C';
            default -> 0;
        };
    }
}
