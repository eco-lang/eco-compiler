package eco.kernel.elm.time;

import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.InvalidPathException;
import java.nio.file.Path;

/**
 * The local time zone as elm/time's native kernel reads it (elm-kernel-cpp/src/time/TimeExports.cpp):
 * the offset {@code localtime_r} gives ({@link #offsetMinutes}, {@code getLocalTimezoneOffset},
 * TimeExports.cpp:80-104) and the zone name ({@link #name}, {@code getTimezoneName},
 * TimeExports.cpp:162-206).
 *
 * <p>The JDK's {@code ZoneId.systemDefault()} is not used: it reads {@code TZ} once at start-up with its
 * own rules (a POSIX rule such as {@code CET-1CEST,M3.5.0,M10.5.0/3} or an unknown id becomes GMT).
 * Instead the offset follows glibc's {@code tzset}/{@code localtime_r}, which the native kernel calls
 * on Linux: {@code TZ} unset reads {@code /etc/localtime}; {@code TZ} empty is UTC; one leading
 * {@code :} is dropped; the value is first read as a TZif file (an absolute path, or a name under
 * {@code $TZDIR}, else {@code /usr/share/zoneinfo}, {@link Tzif}), and failing that parsed as a POSIX
 * rule ({@link PosixTz}); after a TZif file's last transition its footer rule applies. Both are read
 * afresh on every call, as the native Tasks read them each time they run.
 */
public final class LocalZone {
    private LocalZone() {}

    /** glibc's {@code TZDEFAULT}. */
    private static final String TZDEFAULT = "/etc/localtime";
    /** glibc's default {@code TZDIR}, and the native kernel's (TimeExports.cpp:147). */
    private static final String DEFAULT_TZDIR = "/usr/share/zoneinfo";

    /**
     * {@code getLocalTimezoneOffset} (TimeExports.cpp:80-104): {@code tm_gmtoff / 60} of the local time
     * at {@code epochSeconds} (C division, truncating toward zero), minutes east of UTC.
     */
    public static int offsetMinutes(long epochSeconds) {
        return (int) (gmtoff(System.getenv("TZ"), epochSeconds) / 60);
    }

    /** {@link #offsetMinutes(long)} for now. */
    public static int offsetMinutes() {
        return offsetMinutes(Math.floorDiv(System.currentTimeMillis(), 1000L));
    }

    /**
     * {@code tm_gmtoff} (seconds east of UTC) that glibc's {@code localtime_r} gives at
     * {@code epochSeconds} under the {@code TZ} value {@code tz} (null: unset). glibc
     * {@code tzset_internal} (time/tzset.c) and {@code __tz_compute}/{@code __tzfile_compute}.
     */
    public static long gmtoff(String tz, long epochSeconds) {
        String spec = tz;
        if (spec != null && spec.isEmpty()) {
            spec = "Universal"; // "User specified the empty string; use UTC explicitly."
        }
        if (spec != null && spec.startsWith(":")) {
            spec = spec.substring(1);
        }
        if (spec == null) {
            spec = TZDEFAULT;
        }
        Tzif file = Tzif.read(tzfilePath(spec));
        if (file != null) {
            return file.gmtoff(epochSeconds);
        }
        if (spec.isEmpty() || spec.equals(TZDEFAULT)) {
            return 0; // no data file and nothing specified: UTC
        }
        return PosixTz.parse(spec).gmtoff(epochSeconds);
    }

    /** {@code __tzfile_read}'s file name: as given when absolute, else under {@code $TZDIR} or the default. */
    static Path tzfilePath(String file) {
        String f = file.isEmpty() ? "Universal" : file;
        try {
            if (f.startsWith("/")) {
                return Path.of(f);
            }
            String dir = System.getenv("TZDIR");
            if (dir == null || dir.isEmpty()) {
                dir = DEFAULT_TZDIR;
            }
            return Path.of(dir + "/" + f);
        } catch (InvalidPathException e) {
            return null;
        }
    }

    // --- The zone name (TimeExports.cpp:106-206) --------------------------------------------------

    private static boolean isAlpha(char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
    }

    private static boolean isDigit(char c) {
        return c >= '0' && c <= '9';
    }

    /**
     * {@code isIanaShapedZoneId} (TimeExports.cpp:106-136): one or more components separated by single
     * {@code /}, each starting with a letter and made of letters, {@code _} and {@code -}, except that a
     * final component {@code GMT} may be followed by a sign and digits. ({@code std::isalpha} in the C
     * locale: ASCII letters; the value's bytes are its UTF-8, so a non-ASCII character is never a
     * letter, as here.)
     */
    public static boolean isIanaShapedZoneId(String id) {
        if (id.isEmpty() || id.charAt(0) == '/' || id.charAt(id.length() - 1) == '/') {
            return false;
        }
        int pos = 0;
        while (pos <= id.length()) {
            int slash = id.indexOf('/', pos);
            int end = slash < 0 ? id.length() : slash;
            String comp = id.substring(pos, end);
            boolean last = slash < 0;
            if (comp.isEmpty() || !isAlpha(comp.charAt(0))) {
                return false;
            }
            int letters = comp.length();
            if (last && comp.length() > 4 && comp.startsWith("GMT") && (comp.charAt(3) == '+' || comp.charAt(3) == '-')) {
                for (int i = 4; i < comp.length(); i++) {
                    if (!isDigit(comp.charAt(i))) {
                        return false;
                    }
                }
                letters = 3;
            }
            for (int i = 0; i < letters; i++) {
                char c = comp.charAt(i);
                if (!isAlpha(c) && c != '_' && c != '-') {
                    return false;
                }
            }
            if (last) {
                return true;
            }
            pos = slash + 1;
        }
        return false;
    }

    /**
     * {@code zoneNameFromTz} (TimeExports.cpp:138-160): the zone name a {@code TZ} value stands for, or
     * {@code ""}. One leading {@code :} dropped; a path into a zoneinfo directory stands for the part
     * after {@code /zoneinfo/}; then an IANA-shaped id, or (Linux) a relative name without {@code ..}
     * naming a regular file under {@code $TZDIR} or {@code /usr/share/zoneinfo}.
     */
    public static String zoneNameFromTz(String tz) {
        String value = tz;
        if (!value.isEmpty() && value.charAt(0) == ':') {
            value = value.substring(1);
        }
        String zoneinfoPart = "/zoneinfo/";
        int at = value.indexOf(zoneinfoPart);
        if (at >= 0) {
            value = value.substring(at + zoneinfoPart.length());
        }
        if (value.isEmpty()) {
            return "";
        }
        if (isIanaShapedZoneId(value)) {
            return value;
        }
        if (value.charAt(0) != '/' && !value.contains("..")) {
            String dir = System.getenv("TZDIR");
            String path = (dir != null && !dir.isEmpty() ? dir : DEFAULT_TZDIR) + "/" + value;
            try {
                if (Files.isRegularFile(Path.of(path))) {
                    return value;
                }
            } catch (InvalidPathException e) {
                // stat fails on a name the OS cannot hold: no name
            }
        }
        return "";
    }

    /**
     * {@code getTimezoneName} (TimeExports.cpp:162-206), Linux branch: a set, non-empty {@code TZ} alone
     * decides ({@link #zoneNameFromTz}); otherwise the target of the {@code /etc/localtime} symbolic link
     * from just after {@code zoneinfo/}, then the first line of {@code /etc/timezone} without its
     * newline; otherwise {@code ""}.
     */
    public static String name() {
        String tz = System.getenv("TZ");
        if (tz != null && !tz.isEmpty()) {
            return zoneNameFromTz(tz);
        }
        try {
            String target = Files.readSymbolicLink(Path.of("/etc/localtime")).toString();
            if (target.length() > 255) {
                target = target.substring(0, 255); // readlink into a 256-byte buffer
            }
            if (!target.isEmpty()) {
                int found = target.indexOf("zoneinfo/");
                if (found >= 0) {
                    return target.substring(found + "zoneinfo/".length());
                }
            }
        } catch (IOException | UnsupportedOperationException | SecurityException e) {
            // readlink failed (missing, not a link): next source
        }
        try {
            byte[] bytes = Files.readAllBytes(Path.of("/etc/timezone"));
            if (bytes.length > 0) {
                // fgets: up to 255 bytes, through the first newline
                int n = 0;
                while (n < bytes.length && n < 255 && bytes[n] != '\n') {
                    n++;
                }
                // fgets stops at the first NUL byte as a C string would read it
                int nul = 0;
                while (nul < n && bytes[nul] != 0) {
                    nul++;
                }
                return new String(bytes, 0, nul, StandardCharsets.UTF_8);
            }
        } catch (IOException | SecurityException e) {
            // no /etc/timezone
        }
        return "";
    }
}
