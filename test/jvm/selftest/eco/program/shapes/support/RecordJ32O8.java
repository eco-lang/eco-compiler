package eco.program.shapes.support;

import eco.runtime.Record;

/**
 * A hand-written instance of the generated-class contract (design_docs/jvm-backend/values-and-shapes.md §2,
 * "Generated classes") for the layout key R:JJJJJJJJJJJJJJJJJJJJJJJJJJJJJJJJOOOOOOOO: what sub-plan 08 emits as
 * eco/program/shapes/RecordJ32O8. Used by eco.runtime.ShapeClassesTest.
 */
public final class RecordJ32O8 extends Record {
    public final long f0;
    public final long f1;
    public final long f2;
    public final long f3;
    public final long f4;
    public final long f5;
    public final long f6;
    public final long f7;
    public final long f8;
    public final long f9;
    public final long f10;
    public final long f11;
    public final long f12;
    public final long f13;
    public final long f14;
    public final long f15;
    public final long f16;
    public final long f17;
    public final long f18;
    public final long f19;
    public final long f20;
    public final long f21;
    public final long f22;
    public final long f23;
    public final long f24;
    public final long f25;
    public final long f26;
    public final long f27;
    public final long f28;
    public final long f29;
    public final long f30;
    public final long f31;
    public final Object f32;
    public final Object f33;
    public final Object f34;
    public final Object f35;
    public final Object f36;
    public final Object f37;
    public final Object f38;
    public final Object f39;

    public RecordJ32O8(long f0, long f1, long f2, long f3, long f4, long f5, long f6, long f7, long f8, long f9, long f10, long f11, long f12, long f13, long f14, long f15, long f16, long f17, long f18, long f19, long f20, long f21, long f22, long f23, long f24, long f25, long f26, long f27, long f28, long f29, long f30, long f31, Object f32, Object f33, Object f34, Object f35, Object f36, Object f37, Object f38, Object f39) {
        super();
        this.f0 = f0;
        this.f1 = f1;
        this.f2 = f2;
        this.f3 = f3;
        this.f4 = f4;
        this.f5 = f5;
        this.f6 = f6;
        this.f7 = f7;
        this.f8 = f8;
        this.f9 = f9;
        this.f10 = f10;
        this.f11 = f11;
        this.f12 = f12;
        this.f13 = f13;
        this.f14 = f14;
        this.f15 = f15;
        this.f16 = f16;
        this.f17 = f17;
        this.f18 = f18;
        this.f19 = f19;
        this.f20 = f20;
        this.f21 = f21;
        this.f22 = f22;
        this.f23 = f23;
        this.f24 = f24;
        this.f25 = f25;
        this.f26 = f26;
        this.f27 = f27;
        this.f28 = f28;
        this.f29 = f29;
        this.f30 = f30;
        this.f31 = f31;
        this.f32 = f32;
        this.f33 = f33;
        this.f34 = f34;
        this.f35 = f35;
        this.f36 = f36;
        this.f37 = f37;
        this.f38 = f38;
        this.f39 = f39;
    }

    /** The registry's entry: unboxes {@code boxed} (one value per slot, in slot order). */
    public static Object create(Object[] boxed) {
        return new RecordJ32O8(((Long) boxed[0]).longValue(), ((Long) boxed[1]).longValue(), ((Long) boxed[2]).longValue(), ((Long) boxed[3]).longValue(), ((Long) boxed[4]).longValue(), ((Long) boxed[5]).longValue(), ((Long) boxed[6]).longValue(), ((Long) boxed[7]).longValue(), ((Long) boxed[8]).longValue(), ((Long) boxed[9]).longValue(), ((Long) boxed[10]).longValue(), ((Long) boxed[11]).longValue(), ((Long) boxed[12]).longValue(), ((Long) boxed[13]).longValue(), ((Long) boxed[14]).longValue(), ((Long) boxed[15]).longValue(), ((Long) boxed[16]).longValue(), ((Long) boxed[17]).longValue(), ((Long) boxed[18]).longValue(), ((Long) boxed[19]).longValue(), ((Long) boxed[20]).longValue(), ((Long) boxed[21]).longValue(), ((Long) boxed[22]).longValue(), ((Long) boxed[23]).longValue(), ((Long) boxed[24]).longValue(), ((Long) boxed[25]).longValue(), ((Long) boxed[26]).longValue(), ((Long) boxed[27]).longValue(), ((Long) boxed[28]).longValue(), ((Long) boxed[29]).longValue(), ((Long) boxed[30]).longValue(), ((Long) boxed[31]).longValue(), boxed[32], boxed[33], boxed[34], boxed[35], boxed[36], boxed[37], boxed[38], boxed[39]);
    }

    @Override
    public int arity() {
        return 40;
    }

    @Override
    public int kind(int i) {
        return switch (i) {
            case 0 -> 1;
            case 1 -> 1;
            case 2 -> 1;
            case 3 -> 1;
            case 4 -> 1;
            case 5 -> 1;
            case 6 -> 1;
            case 7 -> 1;
            case 8 -> 1;
            case 9 -> 1;
            case 10 -> 1;
            case 11 -> 1;
            case 12 -> 1;
            case 13 -> 1;
            case 14 -> 1;
            case 15 -> 1;
            case 16 -> 1;
            case 17 -> 1;
            case 18 -> 1;
            case 19 -> 1;
            case 20 -> 1;
            case 21 -> 1;
            case 22 -> 1;
            case 23 -> 1;
            case 24 -> 1;
            case 25 -> 1;
            case 26 -> 1;
            case 27 -> 1;
            case 28 -> 1;
            case 29 -> 1;
            case 30 -> 1;
            case 31 -> 1;
            case 32 -> 0;
            case 33 -> 0;
            case 34 -> 0;
            case 35 -> 0;
            case 36 -> 0;
            case 37 -> 0;
            case 38 -> 0;
            case 39 -> 0;
            default -> throw new IndexOutOfBoundsException(i);
        };
    }

    @Override
    public Object get(int i) {
        return switch (i) {
            case 0 -> Long.valueOf(f0);
            case 1 -> Long.valueOf(f1);
            case 2 -> Long.valueOf(f2);
            case 3 -> Long.valueOf(f3);
            case 4 -> Long.valueOf(f4);
            case 5 -> Long.valueOf(f5);
            case 6 -> Long.valueOf(f6);
            case 7 -> Long.valueOf(f7);
            case 8 -> Long.valueOf(f8);
            case 9 -> Long.valueOf(f9);
            case 10 -> Long.valueOf(f10);
            case 11 -> Long.valueOf(f11);
            case 12 -> Long.valueOf(f12);
            case 13 -> Long.valueOf(f13);
            case 14 -> Long.valueOf(f14);
            case 15 -> Long.valueOf(f15);
            case 16 -> Long.valueOf(f16);
            case 17 -> Long.valueOf(f17);
            case 18 -> Long.valueOf(f18);
            case 19 -> Long.valueOf(f19);
            case 20 -> Long.valueOf(f20);
            case 21 -> Long.valueOf(f21);
            case 22 -> Long.valueOf(f22);
            case 23 -> Long.valueOf(f23);
            case 24 -> Long.valueOf(f24);
            case 25 -> Long.valueOf(f25);
            case 26 -> Long.valueOf(f26);
            case 27 -> Long.valueOf(f27);
            case 28 -> Long.valueOf(f28);
            case 29 -> Long.valueOf(f29);
            case 30 -> Long.valueOf(f30);
            case 31 -> Long.valueOf(f31);
            case 32 -> f32;
            case 33 -> f33;
            case 34 -> f34;
            case 35 -> f35;
            case 36 -> f36;
            case 37 -> f37;
            case 38 -> f38;
            case 39 -> f39;
            default -> throw new IndexOutOfBoundsException(i);
        };
    }

    @Override
    public long getLong(int i) {
        return switch (i) {
            case 0 -> f0;
            case 1 -> f1;
            case 2 -> f2;
            case 3 -> f3;
            case 4 -> f4;
            case 5 -> f5;
            case 6 -> f6;
            case 7 -> f7;
            case 8 -> f8;
            case 9 -> f9;
            case 10 -> f10;
            case 11 -> f11;
            case 12 -> f12;
            case 13 -> f13;
            case 14 -> f14;
            case 15 -> f15;
            case 16 -> f16;
            case 17 -> f17;
            case 18 -> f18;
            case 19 -> f19;
            case 20 -> f20;
            case 21 -> f21;
            case 22 -> f22;
            case 23 -> f23;
            case 24 -> f24;
            case 25 -> f25;
            case 26 -> f26;
            case 27 -> f27;
            case 28 -> f28;
            case 29 -> f29;
            case 30 -> f30;
            case 31 -> f31;
            default -> super.getLong(i);
        };
    }
}
