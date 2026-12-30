package eco.kernel.elm.random;

/**
 * The first seed of the Random manager against stock Elm 0.19.1: each number is the one that
 * {@code Debug.log "" (Random.initialSeed x)} prints there. The native manager checks the same numbers when
 * it is compiled (RandomEffectManager.cpp).
 */
public final class RandomManagerTest {
    private RandomManagerTest() {}

    public static void main(String[] args) {
        long[][] seeds = {
            {0L, 1196435762L},
            {42L, 1266345812L},
            {4294967295L, 1194771237L},
            {1766920000000L, 3519714098L},
            {1798453923456L, 1682498994L},
        };
        int failures = 0;
        for (long[] s : seeds) {
            long got = RandomManager.initialSeedState(s[0]);
            if (got != s[1]) {
                failures++;
                System.err.println("FAIL initialSeed " + s[0] + "\n  want: " + s[1] + "\n  got:  " + got);
            }
        }
        System.out.println("RandomManagerTest: " + seeds.length + " checks, " + failures + " failures");
        System.exit(failures == 0 ? 0 : 1);
    }
}
