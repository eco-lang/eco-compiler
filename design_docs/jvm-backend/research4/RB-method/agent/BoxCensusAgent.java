package eco.census;

import java.io.FileWriter;
import java.io.IOException;
import java.io.PrintWriter;
import java.lang.classfile.ClassFile;
import java.lang.classfile.ClassHierarchyResolver;
import java.lang.classfile.ClassModel;
import java.lang.classfile.CodeElement;
import java.lang.classfile.CodeModel;
import java.lang.classfile.CodeTransform;
import java.lang.classfile.Instruction;
import java.lang.classfile.MethodModel;
import java.lang.classfile.MethodTransform;
import java.lang.classfile.Opcode;
import java.lang.classfile.instruction.ArrayStoreInstruction;
import java.lang.classfile.instruction.BranchInstruction;
import java.lang.classfile.instruction.FieldInstruction;
import java.lang.classfile.instruction.InvokeInstruction;
import java.lang.classfile.instruction.ReturnInstruction;
import java.lang.classfile.instruction.StoreInstruction;
import java.lang.constant.ClassDesc;
import java.lang.constant.MethodTypeDesc;
import java.lang.instrument.ClassFileTransformer;
import java.lang.instrument.Instrumentation;
import java.security.ProtectionDomain;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * RB-boxing dynamic census (research4): a Java agent that counts every boxed Int, Float and Char an
 * eco program creates, by call site and cause, without changing the tree.
 *
 * <p>It rewrites, in every class under {@code eco/} (generated program, runtime and kernels), each
 * {@code invokestatic} of {@code Long.valueOf(J)}, {@code Double.valueOf(D)}, {@code ElmChar.of(I)} and
 * {@code Rt.boxInt/boxFloat/boxChar} into a call of the same-named counter here with a site id; and it
 * counts, per site, the calls of the boxed-path entry points: {@code Closure.apply*}, {@code Closure.create},
 * {@code Shapes.record/custom/tuple2/tuple3/cons(Object,Object)}, {@code Rt.record/custom}, the generic
 * {@code get(I)} accessor on shapes, and {@code ListOps.*}. Every 64th box at a site also records the three
 * frames above it (a stack sample, weight 64).
 *
 * <p>The cause of a box is decided at rewrite time from the bytecode after it, by simulating the operand
 * stack until the box is consumed (the classification of census_static.py, on stack-form code).
 *
 * <p>Usage: {@code java -javaagent:box-census-agent.jar=OUT_PREFIX ...}; writes OUT_PREFIX.sites.tsv and
 * OUT_PREFIX.stacks.tsv at exit. A long is "allocating" outside Long's cache [-128, 127]; an ElmChar below
 * 256 and a Boolean never allocate; a Double always does. Each allocating box is 16 bytes (12-byte header
 * with compressed class pointers plus the 4- or 8-byte payload, 8-aligned).
 */
public final class BoxCensusAgent {
    private BoxCensusAgent() {}

    // ------------------------------------------------------------------ site table
    static final Object LOCK = new Object();
    static final List<String[]> SITES = new ArrayList<>();   // id -> {kind, cause, class, method, target}
    static volatile long[] COUNT = new long[1 << 16];
    static volatile long[] ALLOC = new long[1 << 16];
    static final Map<String, long[]> STACKS = new HashMap<>();
    static final int SAMPLE = 64;
    static String out = "box-census";

    static int register(String kind, String cause, String cls, String method, String target) {
        synchronized (LOCK) {
            int id = SITES.size();
            SITES.add(new String[] {kind, cause, cls, method, target});
            if (id >= COUNT.length) {
                long[] c = java.util.Arrays.copyOf(COUNT, COUNT.length * 2);
                long[] a = java.util.Arrays.copyOf(ALLOC, ALLOC.length * 2);
                COUNT = c;
                ALLOC = a;
            }
            return id;
        }
    }

    static void note(int site, boolean allocates) {
        long[] c = COUNT;
        long n = ++c[site];
        if (allocates) {
            ALLOC[site]++;
        }
        if (n % SAMPLE == 1) {
            sample(site);
        }
    }

    static void sample(int site) {
        StringBuilder sb = new StringBuilder();
        StackWalker.getInstance().walk(s -> {
            s.skip(2).limit(4).forEach(f -> sb.append(f.getClassName()).append('.').append(f.getMethodName()).append(" < "));
            return null;
        });
        String key = site + "\t" + sb;
        synchronized (LOCK) {
            STACKS.computeIfAbsent(key, k -> new long[1])[0] += SAMPLE;
        }
    }

    // ------------------------------------------------------------------ counters called by rewritten code
    public static Long lv(long v, int site) {
        note(site, v < -128 || v > 127);
        return Long.valueOf(v);
    }

    public static Double dv(double v, int site) {
        note(site, true);
        return Double.valueOf(v);
    }

    public static eco.runtime.ElmChar cv(int v, int site) {
        note(site, v < 0 || v >= 256);
        return eco.runtime.ElmChar.of(v);
    }

    public static Object bi(long v, int site) {
        note(site, v < -128 || v > 127);
        return Long.valueOf(v);
    }

    public static Object bf(double v, int site) {
        note(site, true);
        return Double.valueOf(v);
    }

    public static Object bc(int v, int site) {
        note(site, v < 0 || v >= 256);
        return eco.runtime.ElmChar.of(v);
    }

    public static void hit(int site) {
        COUNT[site]++;
    }

    // ------------------------------------------------------------------ dump
    static void dump() {
        try (PrintWriter w = new PrintWriter(new FileWriter(out + ".sites.tsv"))) {
            w.println("site\tkind\tcause\tclass\tmethod\ttarget\tcount\tallocating\tbytes");
            synchronized (LOCK) {
                for (int i = 0; i < SITES.size(); i++) {
                    long n = COUNT[i];
                    if (n == 0) {
                        continue;
                    }
                    String[] s = SITES.get(i);
                    long a = ALLOC[i];
                    w.println(i + "\t" + s[0] + "\t" + s[1] + "\t" + s[2] + "\t" + s[3] + "\t" + s[4] + "\t" + n + "\t" + a
                            + "\t" + (a * 16));
                }
            }
        } catch (IOException e) {
            System.err.println("box-census: " + e);
        }
        try (PrintWriter w = new PrintWriter(new FileWriter(out + ".stacks.tsv"))) {
            w.println("site\tframes\tweighted_count");
            synchronized (LOCK) {
                for (Map.Entry<String, long[]> e : STACKS.entrySet()) {
                    w.println(e.getKey() + "\t" + e.getValue()[0]);
                }
            }
        } catch (IOException e) {
            System.err.println("box-census: " + e);
        }
    }

    // ------------------------------------------------------------------ agent
    static final ClassDesc ME = ClassDesc.of("eco.census.BoxCensusAgent");

    public static void premain(String args, Instrumentation inst) {
        if (args != null && !args.isEmpty()) {
            out = args;
        }
        Runtime.getRuntime().addShutdownHook(new Thread(BoxCensusAgent::dump));
        // eco programs end with Runtime.halt (EcoMain.terminate), which skips shutdown hooks: dump from an
        // EcoMain exit hook too (the second dump, if any, rewrites the same files with the same counts).
        try {
            Class<?> m = Class.forName("eco.runtime.EcoMain", true, ClassLoader.getSystemClassLoader());
            m.getMethod("addExitHook", Runnable.class).invoke(null, (Runnable) BoxCensusAgent::dump);
        } catch (Throwable t) {
            System.err.println("box-census: no EcoMain exit hook: " + t);
        }
        inst.addTransformer(new ClassFileTransformer() {
            @Override
            public byte[] transform(ClassLoader loader, String name, Class<?> cls, ProtectionDomain pd, byte[] bytes) {
                if (name == null || !name.startsWith("eco/") || name.startsWith("eco/census/")) {
                    return null;
                }
                try {
                    return rewrite(loader, name, bytes);
                } catch (Throwable t) {
                    System.err.println("box-census: cannot rewrite " + name + ": " + t);
                    return null;
                }
            }
        });
    }

    static boolean isBoxTarget(String owner, String name, String desc) {
        return (owner.equals("java/lang/Long") && name.equals("valueOf") && desc.equals("(J)Ljava/lang/Long;"))
                || (owner.equals("java/lang/Double") && name.equals("valueOf") && desc.equals("(D)Ljava/lang/Double;"))
                || (owner.equals("eco/runtime/ElmChar") && name.equals("of"))
                || (owner.equals("eco/runtime/Rt") && (name.equals("boxInt") || name.equals("boxFloat") || name.equals("boxChar")));
    }

    static String eventOf(String owner, String name, String desc) {
        if (owner.equals("eco/runtime/Closure") && (name.startsWith("apply") || name.equals("create"))) {
            return "Closure." + name;
        }
        if ((owner.equals("eco/runtime/Shapes") || owner.equals("eco/runtime/Rt"))
                && (name.equals("record") || name.equals("custom") || name.equals("tuple2") || name.equals("tuple3")
                    || (name.equals("cons") && desc.startsWith("(Ljava/lang/Object;")))) {
            return owner.substring(owner.lastIndexOf('/') + 1) + "." + name;
        }
        if (name.equals("get") && desc.equals("(I)Ljava/lang/Object;")
                && (owner.startsWith("eco/program/shapes/") || owner.startsWith("eco/runtime/"))) {
            return "shape.get";
        }
        if (owner.equals("eco/runtime/ListOps")) {
            return "ListOps." + name;
        }
        return null;
    }

    static byte[] rewrite(ClassLoader loader, String cname, byte[] bytes) {
        ClassHierarchyResolver res = ClassHierarchyResolver.defaultResolver()
                .orElse(ClassHierarchyResolver.ofResourceParsing(loader == null ? ClassLoader.getSystemClassLoader() : loader))
                .orElse(ClassHierarchyResolver.ofClassLoading(loader == null ? ClassLoader.getSystemClassLoader() : loader));
        ClassFile cf = ClassFile.of(ClassFile.ClassHierarchyResolverOption.of(res));
        ClassModel cm = cf.parse(bytes);
        boolean[] any = {false};
        for (MethodModel mm : cm.methods()) {
            if (mm.code().isEmpty()) {
                continue;
            }
            for (CodeElement e : mm.code().get()) {
                if (e instanceof InvokeInstruction inv) {
                    String o = inv.owner().asInternalName();
                    String n = inv.name().stringValue();
                    String d = inv.type().stringValue();
                    if ((isBoxTarget(o, n, d) && !cname.equals("eco/runtime/ElmChar")) || eventOf(o, n, d) != null) {
                        any[0] = true;
                    }
                }
            }
        }
        if (!any[0]) {
            return null;
        }
        return cf.transformClass(cm, (clb, ce) -> {
            if (ce instanceof MethodModel mm && mm.code().isPresent()) {
                clb.transformMethod(mm, MethodTransform.transformingCode(codeTransform(cname, mm)));
            } else {
                clb.with(ce);
            }
        });
    }

    static CodeTransform codeTransform(String cname, MethodModel mm) {
        CodeModel code = mm.code().get();
        List<CodeElement> els = code.elementList();
        String mname = mm.methodName().stringValue();
        Map<Integer, int[]> plan = new HashMap<>();   // element index -> {site, mode(0 replace box, 1 hit)}
        Map<Integer, String> repl = new HashMap<>();
        for (int i = 0; i < els.size(); i++) {
            if (!(els.get(i) instanceof InvokeInstruction inv)) {
                continue;
            }
            String o = inv.owner().asInternalName();
            String n = inv.name().stringValue();
            String d = inv.type().stringValue();
            if (isBoxTarget(o, n, d) && !cname.equals("eco/runtime/ElmChar")) {
                String kind = d.startsWith("(J") ? "Int" : d.startsWith("(D") ? "Float" : "Char";
                String cause = classify(cname, mname, els, i);
                int site = register(kind, cause, cname, mname, o.substring(o.lastIndexOf('/') + 1) + "." + n);
                plan.put(i, new int[] {site, 0});
                String r;
                if (o.equals("eco/runtime/Rt")) {
                    r = n.equals("boxInt") ? "bi:(JI)Ljava/lang/Object;" : n.equals("boxFloat") ? "bf:(DI)Ljava/lang/Object;"
                            : "bc:(II)Ljava/lang/Object;";
                } else if (o.equals("java/lang/Long")) {
                    r = "lv:(JI)Ljava/lang/Long;";
                } else if (o.equals("java/lang/Double")) {
                    r = "dv:(DI)Ljava/lang/Double;";
                } else {
                    r = "cv:(II)Leco/runtime/ElmChar;";
                }
                repl.put(i, r);
            } else {
                String ev = eventOf(o, n, d);
                if (ev != null) {
                    int site = register("event", ev, cname, mname, ev);
                    plan.put(i, new int[] {site, 1});
                }
            }
        }
        int[] idx = {0};
        return (b, e) -> {
            int i = idx[0]++;
            int[] p = plan.get(i);
            if (p == null) {
                b.with(e);
                return;
            }
            b.loadConstant(p[0]);
            if (p[1] == 0) {
                String[] r = repl.get(i).split(":", 2);
                b.invokestatic(ME, r[0], MethodTypeDesc.ofDescriptor(r[1]));
            } else {
                b.invokestatic(ME, "hit", MethodTypeDesc.ofDescriptor("(I)V"));
                b.with(e);
            }
        };
    }

    // ------------------------------------------------------------------ cause of a box, from the code after it
    static String classify(String cname, String mname, List<CodeElement> els, int at) {
        if (cname.startsWith("eco/program/shapes/")) {
            return "S1 shape-get";
        }
        boolean generated = cname.startsWith("eco/program/");
        boolean entry = mname.endsWith("~entry");
        if (!generated) {
            // A box made inside the runtime or a kernel: named by where it is.
            if (cname.equals("eco/runtime/Rt")) {
                return "RT Rt." + mname;
            }
            return (cname.startsWith("eco/kernel/") ? "KJ " : "RJ ") + cname.substring(cname.lastIndexOf('/') + 1) + "." + mname;
        }
        return simulate(entry, els, at, 0);
    }

    static String simulate(boolean entry, List<CodeElement> els, int at, int hops) {
        int depth = 1;  // our value is on top
        for (int j = at + 1; j < els.size() && j < at + 400; j++) {
            if (!(els.get(j) instanceof Instruction ins)) {
                continue;
            }
            int[] pp = popPush(ins);
            if (pp == null) {
                return "X1 unknown-after:" + ins.opcode();
            }
            if (pp[0] >= depth) {
                // consumed here; a store to a local is followed to the local's next load
                if (ins instanceof StoreInstruction st && hops < 4) {
                    for (int k = j + 1; k < els.size(); k++) {
                        if (els.get(k) instanceof java.lang.classfile.instruction.LoadInstruction ld && ld.slot() == st.slot()) {
                            return simulate(entry, els, k, hops + 1);
                        }
                    }
                }
                return consumer(ins, entry, els, j);
            }
            depth = depth - pp[0] + pp[1];
        }
        return "X1 not-consumed";
    }

    static String consumer(Instruction ins, boolean entry, List<CodeElement> els, int j) {
        if (ins instanceof ReturnInstruction) {
            return entry ? "E1 entry-result" : "R1 return";
        }
        if (ins instanceof BranchInstruction) {
            return "J1 join";
        }
        if (ins instanceof StoreInstruction) {
            return "J1 local(join/later use)";
        }
        if (ins instanceof FieldInstruction f) {
            return f.opcode() == Opcode.PUTSTATIC ? "G1 global" : "F1 heap-slot";
        }
        if (ins instanceof ArrayStoreInstruction) {
            // the array's consumer: the next invoke taking an Object[]
            for (int k = j + 1; k < els.size() && k < j + 2000; k++) {
                if (els.get(k) instanceof InvokeInstruction inv && inv.type().stringValue().contains("[Ljava/lang/Object;")) {
                    return invokeCause(inv);
                }
            }
            return "X1 aastore-unknown";
        }
        if (ins instanceof InvokeInstruction inv) {
            return invokeCause(inv);
        }
        return "X1 other:" + ins.opcode();
    }

    static String invokeCause(InvokeInstruction inv) {
        String o = inv.owner().asInternalName();
        String n = inv.name().stringValue();
        String simple = o.substring(o.lastIndexOf('/') + 1);
        if (o.equals("eco/runtime/Closure")) {
            if (n.startsWith("apply")) {
                return "A1 apply-arg";
            }
            return "P1 pap-capture";
        }
        if (o.equals("eco/kernel/eco/ValueHash")) {
            return "H1 hash";
        }
        if (o.startsWith("eco/kernel/")) {
            return "K1 kernel-arg[" + simple + "." + n + "]";
        }
        if (o.equals("eco/runtime/ListOps") || o.equals("eco/runtime/ListBuilder")) {
            return "L1 listops-arg[" + simple + "." + n + "]";
        }
        if (o.equals("eco/runtime/Rt") && (n.startsWith("dbg") || n.startsWith("debugToString"))) {
            return "D1 dbg";
        }
        if (o.equals("eco/runtime/Rt") && (n.equals("record") || n.equals("custom"))) {
            return "W1 wide-generic-construct";
        }
        if (o.startsWith("eco/program/P") || o.equals("eco/program/Main")) {
            return "C1 direct-call-arg";
        }
        if (n.equals("<init>")) {
            return "F1 heap-slot";
        }
        return "O1 runtime-arg[" + simple + "." + n + "]";
    }

    /** {pops, pushes} in values (a long or double counts as one value), or null for an unknown instruction. */
    static int[] popPush(Instruction ins) {
        if (ins instanceof InvokeInstruction inv) {
            MethodTypeDesc t = inv.typeSymbol();
            int pops = t.parameterCount() + (inv.opcode() == Opcode.INVOKESTATIC ? 0 : 1);
            int push = t.returnType().descriptorString().equals("V") ? 0 : 1;
            return new int[] {pops, push};
        }
        switch (ins.opcode()) {
            case ACONST_NULL, ICONST_M1, ICONST_0, ICONST_1, ICONST_2, ICONST_3, ICONST_4, ICONST_5, LCONST_0, LCONST_1,
                 FCONST_0, FCONST_1, FCONST_2, DCONST_0, DCONST_1, BIPUSH, SIPUSH, LDC, LDC_W, LDC2_W, ILOAD, LLOAD, FLOAD,
                 DLOAD, ALOAD, ILOAD_0, ILOAD_1, ILOAD_2, ILOAD_3, LLOAD_0, LLOAD_1, LLOAD_2, LLOAD_3, FLOAD_0, FLOAD_1,
                 FLOAD_2, FLOAD_3, DLOAD_0, DLOAD_1, DLOAD_2, DLOAD_3, ALOAD_0, ALOAD_1, ALOAD_2, ALOAD_3, GETSTATIC, NEW,
                 DUP:
                return new int[] {0, 1};
            case ISTORE, LSTORE, FSTORE, DSTORE, ASTORE, ISTORE_0, ISTORE_1, ISTORE_2, ISTORE_3, LSTORE_0, LSTORE_1,
                 LSTORE_2, LSTORE_3, FSTORE_0, FSTORE_1, FSTORE_2, FSTORE_3, DSTORE_0, DSTORE_1, DSTORE_2, DSTORE_3, ASTORE_0,
                 ASTORE_1, ASTORE_2, ASTORE_3, POP, PUTSTATIC, IFEQ, IFNE, IFLT, IFGE, IFGT, IFLE, IFNULL, IFNONNULL,
                 TABLESWITCH, LOOKUPSWITCH, IRETURN, LRETURN, FRETURN, DRETURN, ARETURN, ATHROW, MONITORENTER, MONITOREXIT:
                return new int[] {1, 0};
            case GETFIELD, CHECKCAST, INSTANCEOF, ANEWARRAY, NEWARRAY, ARRAYLENGTH, I2L, I2F, I2D, L2I, L2F, L2D, F2I, F2L,
                 F2D, D2I, D2L, D2F, I2B, I2C, I2S, INEG, LNEG, FNEG, DNEG:
                return new int[] {1, 1};
            case IALOAD, LALOAD, FALOAD, DALOAD, AALOAD, BALOAD, CALOAD, SALOAD, IADD, LADD, FADD, DADD, ISUB, LSUB, FSUB,
                 DSUB, IMUL, LMUL, FMUL, DMUL, IDIV, LDIV, FDIV, DDIV, IREM, LREM, FREM, DREM, ISHL, LSHL, ISHR, LSHR, IUSHR,
                 LUSHR, IAND, LAND, IOR, LOR, IXOR, LXOR, LCMP, FCMPL, FCMPG, DCMPL, DCMPG:
                return new int[] {2, 1};
            case PUTFIELD, IF_ICMPEQ, IF_ICMPNE, IF_ICMPLT, IF_ICMPGE, IF_ICMPGT, IF_ICMPLE, IF_ACMPEQ, IF_ACMPNE, POP2:
                return new int[] {2, 0};
            case IASTORE, LASTORE, FASTORE, DASTORE, AASTORE, BASTORE, CASTORE, SASTORE:
                return new int[] {3, 0};
            case GOTO, GOTO_W, NOP, IINC, RETURN:
                return new int[] {0, 0};
            case SWAP:
                return new int[] {2, 2};
            case DUP_X1:
                return new int[] {2, 3};
            default:
                return null;
        }
    }
}
