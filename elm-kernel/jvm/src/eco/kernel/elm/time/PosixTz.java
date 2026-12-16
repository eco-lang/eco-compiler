package eco.kernel.elm.time;

/**
 * A POSIX {@code TZ} rule such as {@code CET-1CEST,M3.5.0,M10.5.0/3}, parsed and evaluated as glibc
 * does (time/tzset.c: {@code __tzset_parse_tz}, {@code parse_tzname}, {@code parse_offset},
 * {@code parse_rule}, {@code compute_change}, {@code __tz_compute}), so that {@code Time.here} and
 * {@code Time.getZoneName}'s offset agree with the native kernel's {@code localtime_r}.
 *
 * <p>A value whose standard name or offset does not parse is UTC. A DST name without an offset is one
 * hour ahead of standard time. A DST name without rules gets {@code M3.2.0,M11.1.0}, glibc's built-in
 * default (glibc first tries the {@code posixrules} file; that variant is not modelled). A rule that
 * fails to parse leaves glibc's zeroed rule (day 0 of the year, 00:00), as glibc does.
 */
final class PosixTz {
    private static final long SECSPERDAY = 86400;

    private enum Kind { J0, J1, M }

    /** One of glibc's {@code tz_rule}s: the offset in effect after the change, and when the change is. */
    private static final class Rule {
        long offset;
        Kind type = Kind.J0;
        int m;
        int n;
        int d;
        long secs;
    }

    private final Rule[] rules = {new Rule(), new Rule()};
    private final String s;
    private int p;

    private PosixTz(String s) {
        this.s = s;
    }

    private char at(int i) {
        return i < s.length() ? s.charAt(i) : '\0';
    }

    private static boolean isAlpha(char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    }

    private static boolean isDigit(char c) {
        return c >= '0' && c <= '9';
    }

    /** {@code __tzset_parse_tz}. */
    static PosixTz parse(String spec) {
        PosixTz z = new PosixTz(spec);
        if (z.parseTzname() && z.parseOffset(0)) {
            if (z.at(z.p) != '\0') {
                if (z.parseTzname()) {
                    z.parseOffset(1);
                    // No rule (end, or a lone trailing comma): glibc's posixrules file, else the default.
                }
                if (z.parseRule(0)) {
                    z.parseRule(1);
                }
            } else {
                z.rules[1].offset = z.rules[0].offset;
            }
        }
        return z;
    }

    /** {@code parse_tzname}: three or more letters, or {@code <...>} of three or more [A-Za-z0-9+-]. */
    private boolean parseTzname() {
        int q = p;
        while (isAlpha(at(q))) {
            q++;
        }
        if (q - p < 3) {
            q = p;
            if (at(q++) != '<') {
                return false;
            }
            int start = q;
            while (isAlpha(at(q)) || isDigit(at(q)) || at(q) == '+' || at(q) == '-') {
                q++;
            }
            int len = q - start;
            if (at(q++) != '>' || len < 3) {
                return false;
            }
        }
        p = q;
        return true;
    }

    /**
     * {@code sscanf("%hu%n:%hu%n:%hu%n")} from {@code p}: fills {@code out} with hh, mm, ss (absent parts
     * left as given) and returns the units consumed through the last part read, or -1 if no hour.
     */
    private int scanHms(int from, int[] out) {
        int q = from;
        int[] r = scanNum(q);
        if (r == null) {
            return -1;
        }
        out[0] = r[0];
        q = r[1];
        int consumed = q - from;
        if (at(q) == ':') {
            r = scanNum(q + 1);
            if (r != null) {
                out[1] = r[0];
                q = r[1];
                consumed = q - from;
                if (at(q) == ':') {
                    r = scanNum(q + 1);
                    if (r != null) {
                        out[2] = r[0];
                        consumed = r[1] - from;
                    }
                }
            }
        }
        return consumed;
    }

    /** {@code %hu}: decimal digits as an unsigned short (wrapping), and the index after them; null if none. */
    private int[] scanNum(int from) {
        int q = from;
        int v = 0;
        while (isDigit(at(q))) {
            v = (v * 10 + (at(q) - '0')) & 0xFFFF;
            q++;
        }
        return q == from ? null : new int[] {v, q};
    }

    /** {@code parse_offset}: {@code [+-]hh[:mm[:ss]]}, west positive in the text, stored east positive. */
    private boolean parseOffset(int which) {
        char c = at(p);
        if (which == 0 && (c == '\0' || (c != '+' && c != '-' && !isDigit(c)))) {
            return false;
        }
        long sign;
        if (c == '+' || c == '-') {
            sign = c == '-' ? 1 : -1;
            p++;
        } else {
            sign = -1;
        }
        int[] hms = {0, 0, 0};
        int consumed = scanHms(p, hms);
        if (consumed > 0) {
            rules[which].offset = sign * (Math.min(hms[2], 59) + Math.min(hms[1], 59) * 60L + Math.min(hms[0], 24) * 3600L);
        } else {
            consumed = 0;
            if (which == 0) {
                rules[0].offset = 0;
                return false;
            }
            rules[1].offset = rules[0].offset + 3600;
        }
        p += consumed;
        return true;
    }

    /** {@code parse_rule}: {@code [,](Jn|n|Mm.w.d)[/[-]hh[:mm[:ss]]]}, or the US default at the end. */
    private boolean parseRule(int which) {
        Rule r = rules[which];
        int q = p;
        if (at(q) == ',') {
            q++;
        }
        char c = at(q);
        if (c == 'J' || isDigit(c)) {
            Kind type = c == 'J' ? Kind.J1 : Kind.J0;
            r.type = type;
            if (type == Kind.J1 && !isDigit(at(++q))) {
                return false;
            }
            int start = q;
            long d = 0;
            while (isDigit(at(q))) {
                d = Math.min(d * 10 + (at(q) - '0'), 1_000_000L);
                q++;
            }
            if (q == start || d > 365) {
                return false;
            }
            if (type == Kind.J1 && d == 0) {
                return false;
            }
            r.d = (int) d;
        } else if (c == 'M') {
            r.type = Kind.M;
            int[] m = scanNum(q + 1);
            if (m == null || at(m[1]) != '.') {
                return false;
            }
            int[] n = scanNum(m[1] + 1);
            if (n == null || at(n[1]) != '.') {
                return false;
            }
            int[] d = scanNum(n[1] + 1);
            if (d == null) {
                return false;
            }
            r.m = m[0];
            r.n = n[0];
            r.d = d[0];
            if (r.m < 1 || r.m > 12 || r.n < 1 || r.n > 5 || r.d > 6) {
                return false;
            }
            q = d[1];
        } else if (c == '\0') {
            r.type = Kind.M;
            if (which == 0) {
                r.m = 3;
                r.n = 2;
            } else {
                r.m = 11;
                r.n = 1;
            }
            r.d = 0;
        } else {
            return false;
        }

        c = at(q);
        if (c != '\0' && c != '/' && c != ',') {
            return false;
        } else if (c == '/') {
            q++;
            if (at(q) == '\0') {
                return false;
            }
            boolean negative = at(q) == '-';
            if (negative) {
                q++;
            }
            int[] hms = {2, 0, 0};
            int consumed = scanHms(q, hms);
            if (consumed > 0) {
                q += consumed;
            }
            r.secs = (negative ? -1 : 1) * (hms[0] * 3600L + hms[1] * 60L + hms[2]);
        } else {
            r.secs = 2 * 3600;
        }
        p = q;
        return true;
    }

    private static boolean isLeap(long year) {
        return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    }

    /** glibc's {@code __mon_yday}: days before each month, index 0..12. */
    private static final int[][] MON_YDAY = {
        {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334, 365},
        {0, 31, 60, 91, 121, 152, 182, 213, 244, 274, 305, 335, 366},
    };

    /** {@code compute_change}: when {@code rule} takes effect in {@code year}, seconds since the epoch. */
    private static long change(Rule rule, long year) {
        long t;
        if (year > 1970) {
            t = ((year - 1970) * 365
                    + ((year - 1) / 4 - 1970 / 4)
                    - ((year - 1) / 100 - 1970 / 100)
                    + ((year - 1) / 400 - 1970 / 400)) * SECSPERDAY;
        } else {
            t = 0;
        }
        switch (rule.type) {
            case J1 -> {
                t += (rule.d - 1) * SECSPERDAY;
                if (rule.d >= 60 && isLeap(year)) {
                    t += SECSPERDAY;
                }
            }
            case J0 -> t += rule.d * SECSPERDAY;
            case M -> {
                int[] myday = MON_YDAY[isLeap(year) ? 1 : 0];
                t += myday[rule.m - 1] * SECSPERDAY;
                // Zeller's congruence: the day of the week of the month's first day.
                long m1 = (rule.m + 9) % 12 + 1;
                long yy0 = rule.m <= 2 ? year - 1 : year;
                long yy1 = yy0 / 100;
                long yy2 = yy0 % 100;
                long dow = ((26 * m1 - 2) / 10 + 1 + yy2 + yy2 / 4 + yy1 / 4 - 2 * yy1) % 7;
                if (dow < 0) {
                    dow += 7;
                }
                long d = rule.d - dow;
                if (d < 0) {
                    d += 7;
                }
                for (int i = 1; i < rule.n; i++) {
                    if (d + 7 >= myday[rule.m] - myday[rule.m - 1]) {
                        break;
                    }
                    d += 7;
                }
                t += d * SECSPERDAY;
            }
            default -> throw new AssertionError(rule.type);
        }
        return t - rule.offset + rule.secs;
    }

    /** {@code __tz_compute} with {@code use_localtime}: {@code tm_gmtoff} at {@code timer}. */
    long gmtoff(long timer) {
        long year = java.time.Instant.ofEpochSecond(timer).atOffset(java.time.ZoneOffset.UTC).getYear();
        long c0 = change(rules[0], year);
        long c1 = change(rules[1], year);
        boolean isdst = c0 > c1 ? (timer < c1 || timer >= c0) : (timer >= c0 && timer < c1);
        return rules[isdst ? 1 : 0].offset;
    }
}
