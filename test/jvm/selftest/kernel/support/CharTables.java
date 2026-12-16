package kernel.support;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.HashMap;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * The native case-mapping tables kUpper and kLower, read directly from
 * runtime/src/allocator/CaseMapTables.hpp, so CharTest checks the generated Java tables against their
 * source rather than against themselves.
 */
public record CharTables(Map<Integer, Integer> upper, Map<Integer, Integer> lower) {
    private static final Pattern TABLE =
            Pattern.compile("CasePair (k\\w+)\\[\\d+\\] = \\{(.*?)\\n\\};", Pattern.DOTALL);
    private static final Pattern PAIR = Pattern.compile("\\{0x([0-9A-Fa-f]+), 0x([0-9A-Fa-f]+)\\}");

    /**
     * Reads the tables from the source tree: the first CaseMapTables.hpp found under
     * runtime/src/allocator of the working directory or one of its parents; null when none is found.
     */
    public static CharTables load() {
        Path dir = Path.of("").toAbsolutePath();
        while (dir != null) {
            Path f = dir.resolve("runtime/src/allocator/CaseMapTables.hpp");
            if (Files.isRegularFile(f)) {
                try {
                    return parse(Files.readString(f, StandardCharsets.UTF_8));
                } catch (IOException e) {
                    throw new java.io.UncheckedIOException(e);
                }
            }
            dir = dir.getParent();
        }
        return null;
    }

    private static CharTables parse(String text) {
        Map<String, Map<Integer, Integer>> tables = new HashMap<>();
        Matcher m = TABLE.matcher(text);
        while (m.find()) {
            Map<Integer, Integer> pairs = new HashMap<>();
            Matcher p = PAIR.matcher(m.group(2));
            while (p.find()) {
                pairs.put(Integer.parseInt(p.group(1), 16), Integer.parseInt(p.group(2), 16));
            }
            tables.put(m.group(1), pairs);
        }
        return new CharTables(tables.get("kUpper"), tables.get("kLower"));
    }
}
