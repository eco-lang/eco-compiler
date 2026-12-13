package rcsize;

import java.lang.management.ManagementFactory;
import java.util.function.IntFunction;

/** Allocated bytes per object, from the thread allocation counter (RC-hashing.md section 4). */
public final class Size {
    private Size() {}

    static Object[] keep = new Object[1 << 20];

    static long per(IntFunction<Object> f) {
        com.sun.management.ThreadMXBean mx = (com.sun.management.ThreadMXBean) ManagementFactory.getThreadMXBean();
        long id = Thread.currentThread().threadId();
        for (int i = 0; i < keep.length; i++) keep[i] = f.apply(i);
        long b0 = mx.getThreadAllocatedBytes(id);
        for (int i = 0; i < keep.length; i++) keep[i] = f.apply(i);
        long b1 = mx.getThreadAllocatedBytes(id);
        return Math.round((b1 - b0) / (double) keep.length);
    }

    public static void main(String[] args) {
        Object x = "x";
        System.out.println("CustomO3      " + per(i -> new eco.runtime.shape.CustomO3(9, x, x, x)));
        System.out.println("NodeO3H(slot) " + per(i -> new rcbench.NodeO3H(9, x, x, x)));
        System.out.println("CustomO2      " + per(i -> new eco.runtime.shape.CustomO2(9, x, x)));
        System.out.println("CustomO       " + per(i -> new eco.runtime.shape.CustomO(9, x)));
        System.out.println("Hashed        " + per(i -> eco.kernel.eco.RcHashedAccess.wrap(i | 1, x)));
    }
}
