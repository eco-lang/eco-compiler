import java.lang.classfile.*;
import java.lang.constant.*;
import java.lang.invoke.*;
import java.nio.file.*;
import static java.lang.constant.ConstantDescs.*;

/** Generates the "mhfield" (Eco today) start-up variant with the ClassFile API: per target a static
 *  entry e{k}(Object[])Object that unboxes, computes, boxes; each site does
 *  ldc MethodHandle(e{k}); Closure.create(mh, 2, new Object[]{Long.valueOf(acc)}); Closure.apply1(c, Long). */
public class GenMh {
    public static void main(String[] a) throws Exception {
        Path out = Path.of(a[0]); int n = Integer.parseInt(a[1]); int G = 500;
        int groups = (n + G - 1) / G;
        ClassDesc OBJ = CD_Object, OARR = CD_Object.arrayType(), LONG = ClassDesc.of("java.lang.Long");
        ClassDesc CLO = ClassDesc.of("b.Clo");
        MethodTypeDesc ENTRY = MethodTypeDesc.of(OBJ, OARR);
        for (int g = 0; g < groups; g++) {
            final int gg = g;
            ClassDesc me = ClassDesc.of("b.M" + g);
            byte[] bytes = ClassFile.of().build(me, cb -> {
                cb.withFlags(ClassFile.ACC_PUBLIC | ClassFile.ACC_FINAL);
                for (int k = gg * G; k < Math.min(n, (gg + 1) * G); k++) {
                    final long kk = k;
                    cb.withMethodBody("e" + k, ENTRY, ClassFile.ACC_PUBLIC | ClassFile.ACC_STATIC, c -> {
                        c.aload(0).iconst_1().aaload().checkcast(LONG).invokevirtual(LONG, "longValue", MethodTypeDesc.of(CD_long))
                         .ldc(31L).lmul()
                         .aload(0).iconst_0().aaload().checkcast(LONG).invokevirtual(LONG, "longValue", MethodTypeDesc.of(CD_long))
                         .ladd().ldc(kk).lxor()
                         .invokestatic(LONG, "valueOf", MethodTypeDesc.of(LONG, CD_long)).areturn();
                    });
                }
                cb.withMethodBody("run", MethodTypeDesc.of(CD_long, CD_long), ClassFile.ACC_PUBLIC | ClassFile.ACC_STATIC, c -> {
                    for (int k = gg * G; k < Math.min(n, (gg + 1) * G); k++) {
                        DirectMethodHandleDesc h = MethodHandleDesc.ofMethod(DirectMethodHandleDesc.Kind.STATIC, me, "e" + k, ENTRY);
                        c.lload(0)                                  // acc
                         .ldc(h).iconst_2().iconst_1().anewarray(OBJ).dup().iconst_0()
                         .lload(0).invokestatic(LONG, "valueOf", MethodTypeDesc.of(LONG, CD_long)).aastore()
                         .invokestatic(CLO, "create", MethodTypeDesc.of(OBJ, CD_MethodHandle, CD_int, OARR))
                         .ldc((long) k).invokestatic(LONG, "valueOf", MethodTypeDesc.of(LONG, CD_long))
                         .invokestatic(CLO, "apply1", MethodTypeDesc.of(OBJ, OBJ, OBJ))
                         .checkcast(LONG).invokevirtual(LONG, "longValue", MethodTypeDesc.of(CD_long))
                         .ladd().lstore(0);
                    }
                    c.lload(0).lreturn();
                });
            });
            Files.createDirectories(out.resolve("b"));
            Files.write(out.resolve("b/M" + g + ".class"), bytes);
        }
        StringBuilder calls = new StringBuilder();
        for (int g = 0; g < groups; g++) calls.append("    acc = M").append(g).append(".run(acc);\n");
        Files.writeString(out.resolve("b/MainM.java"), "package b;\npublic final class MainM {\n  public static void main(String[] a) {\n    long t0 = System.nanoTime(); long acc = 1;\n" + calls
            + "    long t1 = System.nanoTime();\n    System.out.println(\"M n=" + n + " acc=\" + acc + \" ms=\" + (t1 - t0) / 1e6 + \" classes=\" + java.lang.management.ManagementFactory.getClassLoadingMXBean().getTotalLoadedClassCount());\n  } }\n");
    }
}
