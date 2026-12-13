package eco.tools.boxcensus;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.regex.Pattern;

/**
 * The box census's allow-list (README.md, "Allow-list"): glob patterns over the string
 * {@code "<cause> @ <class>.<method>"} (class with dots, e.g. {@code KJ elm.bytes.Reads @
 * eco.kernel.elm.bytes.Reads.result}); {@code *} matches any text, {@code ?} one character; a pattern
 * must match the whole string. One pattern per line; blank lines and text from {@code #} on are ignored.
 *
 * <p>From a Markdown file ({@code .md}) only the lines inside fenced blocks whose info string is
 * {@code box-allowlist <section>} are read ({@code design_docs/jvm-backend/box-allowlist.md} keeps the
 * reasons and the list together); a file name may end in {@code #<section>} (default {@code runtime}).
 */
public final class AllowList {
    private final List<Pattern> patterns;
    private final List<String> sources;

    private AllowList(List<Pattern> patterns, List<String> sources) {
        this.patterns = patterns;
        this.sources = sources;
    }

    /** The empty list (nothing allowed). */
    public static AllowList none() {
        return new AllowList(List.of(), List.of());
    }

    /** Reads {@code spec} = {@code <file>[#<section>]}. */
    public static AllowList load(String spec) throws IOException {
        String file = spec;
        String section = "runtime";
        int hash = spec.lastIndexOf('#');
        if (hash > 0) {
            file = spec.substring(0, hash);
            section = spec.substring(hash + 1);
        }
        List<String> lines = Files.readAllLines(Path.of(file), StandardCharsets.UTF_8);
        List<String> body = new ArrayList<>();
        if (file.endsWith(".md")) {
            boolean in = false;
            boolean found = false;
            for (String l : lines) {
                String t = l.strip();
                if (!in && t.startsWith("```") && t.substring(3).strip().equals("box-allowlist " + section)) {
                    in = true;
                    found = true;
                } else if (in && t.startsWith("```")) {
                    in = false;
                } else if (in) {
                    body.add(l);
                }
            }
            if (!found) {
                throw new IOException(file + ": no ```box-allowlist " + section + " block");
            }
        } else {
            body.addAll(lines);
        }
        List<Pattern> ps = new ArrayList<>();
        List<String> src = new ArrayList<>();
        for (String l : body) {
            int c = l.indexOf('#');
            String t = (c >= 0 ? l.substring(0, c) : l).strip();
            if (t.isEmpty()) {
                continue;
            }
            ps.add(glob(t));
            src.add(t);
        }
        return new AllowList(ps, src);
    }

    static Pattern glob(String g) {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < g.length(); i++) {
            char ch = g.charAt(i);
            if (ch == '*') {
                sb.append(".*");
            } else if (ch == '?') {
                sb.append('.');
            } else {
                sb.append(Pattern.quote(String.valueOf(ch)));
            }
        }
        return Pattern.compile(sb.toString(), Pattern.DOTALL);
    }

    /** The subject string a pattern is matched against. */
    public static String subject(String cause, String cls, String method) {
        return cause + " @ " + cls.replace('/', '.') + "." + method;
    }

    /** The first pattern allowing this box, or null. */
    public String allows(String cause, String cls, String method) {
        String s = subject(cause, cls, method);
        for (int i = 0; i < patterns.size(); i++) {
            if (patterns.get(i).matcher(s).matches()) {
                return sources.get(i);
            }
        }
        return null;
    }

    public int size() {
        return patterns.size();
    }
}
