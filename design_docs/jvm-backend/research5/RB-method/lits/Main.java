/** Times the initialisation of 12 literal-holder classes in a fresh JVM (arg: L or J). */
final class Main {
    private Main() {}

    public static void main(String[] args) {
        long t0 = System.nanoTime();
        Object[] o;
        if (args[0].equals("L")) {
            o = new Object[] {L0.first(), L1.first(), L2.first(), L3.first(), L4.first(), L5.first(), L6.first(),
                L7.first(), L8.first(), L9.first(), L10.first(), L11.first()};
        } else {
            o = new Object[] {J0.first(), J1.first(), J2.first(), J3.first(), J4.first(), J5.first(), J6.first(),
                J7.first(), J8.first(), J9.first(), J10.first(), J11.first()};
        }
        long t1 = System.nanoTime();
        System.out.printf("%s\tinit 12 holder classes\t%.2f ms\t%d%n", args[0], (t1 - t0) / 1e6, o.length);
    }
}
