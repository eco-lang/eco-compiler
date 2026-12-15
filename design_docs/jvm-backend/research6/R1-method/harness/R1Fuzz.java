package eco.runtime;

import java.util.Random;

/** The patched EStrs.indexOf against a naive unit loop, on random haystacks big enough for the view. */
public final class R1Fuzz {
    private R1Fuzz() {}

    static int naive(char[] h, char[] nd, int from) {
        outer:
        for (int i = Math.max(0, from); i <= h.length - nd.length; i++) {
            for (int k = 0; k < nd.length; k++) if (h[i + k] != nd[k]) continue outer;
            return i;
        }
        return -1;
    }

    public static void main(String[] args) {
        Random rnd = new Random(42);
        String[] alphabets = {"ab", "abc|", "aZ.0", "aéb", "x😀y\ud800"};
        int checks = 0;
        for (int t = 0; t < 400; t++) {
            String al = alphabets[t % alphabets.length];
            int n = 4096 + rnd.nextInt(20000);
            char[] h = new char[n];
            for (int i = 0; i < n; i++) h[i] = al.charAt(rnd.nextInt(al.length()));
            Object hs = EStrs.fromUnits(h, 0, n);
            for (int q = 0; q < 12; q++) {
                int m = 1 + rnd.nextInt(q < 6 ? 4 : 20);
                char[] nd = new char[m];
                if (rnd.nextBoolean()) {
                    int at = rnd.nextInt(n - m + 1);
                    System.arraycopy(h, at, nd, 0, m);
                } else {
                    for (int i = 0; i < m; i++) nd[i] = al.charAt(rnd.nextInt(al.length()));
                }
                Object ns = EStrs.fromUnits(nd, 0, m);
                for (int from : new int[] {0, rnd.nextInt(n), n - m}) {
                    int want = naive(h, nd, from);
                    for (int rep = 0; rep < 3; rep++) {
                        int got = EStrs.indexOf(hs, ns, from);
                        if (got != want) {
                            System.out.println("MISMATCH t=" + t + " m=" + m + " from=" + from + " want " + want + " got " + got);
                            System.exit(1);
                        }
                        checks++;
                    }
                }
            }
        }
        System.out.println("ok " + checks + " checks");
    }
}
