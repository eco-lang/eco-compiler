package eco.runtime;

/** Adversarial inputs for the rare-unit view search: ns per indexOf over 1 MiB. */
public final class R1Adv {
    private R1Adv() {}

    public static void main(String[] args) {
        int n = 1 << 20;
        StringBuilder a = new StringBuilder(n), p = new StringBuilder(n), d = new StringBuilder(n);
        for (int i = 0; i < n; i++) {
            a.append('a');
            p.append(i % 32 == 0 ? '|' : (char) ('a' + i % 8));
            d.append((char) ('0' + i % 10));
        }
        Object[][] cases = {
            {EStrs.fromJava(a.toString()), EStrs.fromJava("aaab"), "all 'a', needle aaab"},
            {EStrs.fromJava(p.toString()), EStrs.fromJava("|zzz|"), "'|' every 32, needle |zzz|"},
            {EStrs.fromJava(p.toString()), EStrs.fromJava("|abcdefgh"), "'|' every 32, needle |abcdefgh"},
            {EStrs.fromJava(d.toString()), EStrs.fromJava("0123456789x"), "digits, needle 0123456789x"},
            {EStrs.fromJava(d.toString() + "\u00e9"), EStrs.fromJava("0123456789x"), "digits (UTF-16), needle 0123456789x"},
        };
        for (Object[] c : cases) {
            Object h = c[0], nd = c[1];
            double t = R1Bench.time(() -> EStrs.indexOf(h, nd, 0), 600_000_000L);
            EStr fh = EStrs.flat(h), fn = EStrs.flat(nd);
            double t2 = R1Bench.time(() -> fh.a != null ? R1Alt.fl(fh, fn, 0) : R1Alt.flChars(fh, fn, 0), 600_000_000L);
            System.out.printf("%-40s %9.0f ns   (pure-Java first+last pair filter: %9.0f ns)%n", c[2], t, t2);
        }
    }
}
