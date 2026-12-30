package eco.runtime.platform;

import java.util.List;

/**
 * NativeHashOrder against orders the real libstdc++ {@code std::unordered_map<std::string, int>}
 * printed (clang++ -std=c++20, Debian libstdc++; the program inserted each line's keys with
 * {@code operator[]}, printed its iteration order, then twice cleared a second map and refilled it in
 * the first map's order, printing each time: PlatformRuntime's {@code managers_} and
 * {@code effectsScratch_}). Covers the first growth to 13 buckets, a rehash at 14 and 29 elements,
 * and a scratch table whose first and later dispatch orders differ.
 */
public final class NativeHashOrderTest {
    private NativeHashOrderTest() {}

    private static int failures;
    private static int checks;

    private static void check(String keys, String managers, String scratch1, String scratch2) {
        NativeHashOrder m = new NativeHashOrder();
        for (String k : keys.split(" ")) {
            m.insert(k);
        }
        eq(keys + " managers_", managers, String.join(" ", m.order()));
        NativeHashOrder s = new NativeHashOrder();
        String[] want = {scratch1, scratch2};
        for (int d = 0; d < 2; d++) {
            s.clear();
            for (String k : m.order()) {
                s.insert(k);
            }
            eq(keys + " scratch #" + (d + 1), want[d], String.join(" ", s.order()));
        }
    }

    private static void eq(String what, String want, String got) {
        checks++;
        if (!want.equals(got)) {
            failures++;
            System.err.println("FAIL " + what + "\n  want: " + want + "\n  got:  " + got);
        }
    }

    public static void main(String[] args) {
        eq("hash(Time)", "11539893726718517993", Long.toUnsignedString(NativeHashOrder.hash("Time")));
        check("Time Http Task Random", "Random Task Http Time", "Time Http Task Random", "Time Http Task Random");
        check("Time Http Task Random echoOut echoIn", "echoIn echoOut Random Task Http Time",
                "Time Http Task Random echoOut echoIn", "Time Http Task Random echoOut echoIn");
        check("Time Http Task Random System Terminal FileSystem ChildProcess Socket Socket.Udp Http.Server WebSocket",
                "Socket Http.Server ChildProcess Socket.Udp FileSystem Terminal Random Task WebSocket System Http Time",
                "Time Http System WebSocket Task Random Terminal FileSystem Socket.Udp ChildProcess Http.Server Socket",
                "Time Http System WebSocket Task Random Terminal FileSystem Socket.Udp ChildProcess Http.Server Socket");
        check("Time Http Task Random a b c d e f g h i j k l m n o p q r s t u v w x y z",
                "z i j c p u b Http Random y Task d k h n e a f Time g l m q r s o v t w x",
                "x d k Random y Http b Task p u n h c j i z w e a f Time g l m q r s v o t",
                "x w t v o s r q m l g Time f a e n h k d Task y Random Http b u p c j i z");
        // A duplicate insertion keeps the first place.
        NativeHashOrder d = new NativeHashOrder();
        for (String k : List.of("Time", "Http", "Task", "Time")) {
            d.insert(k);
        }
        eq("duplicate", "Task Http Time", String.join(" ", d.order()));
        System.out.println("NativeHashOrderTest: " + checks + " checks, " + failures + " failures");
        System.exit(failures == 0 ? 0 : 1);
    }
}
