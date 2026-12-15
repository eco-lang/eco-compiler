package eco.tools.boxcensus;

import java.lang.classfile.CodeElement;
import java.lang.classfile.Instruction;
import java.lang.classfile.Opcode;
import java.lang.classfile.instruction.ArrayStoreInstruction;
import java.lang.classfile.instruction.BranchInstruction;
import java.lang.classfile.instruction.FieldInstruction;
import java.lang.classfile.instruction.InvokeDynamicInstruction;
import java.lang.classfile.instruction.InvokeInstruction;
import java.lang.classfile.instruction.LoadInstruction;
import java.lang.classfile.instruction.ReturnInstruction;
import java.lang.classfile.instruction.StoreInstruction;
import java.lang.constant.MethodTypeDesc;
import java.util.List;
import java.util.regex.Pattern;

/**
 * What counts as a primitive box and what caused it: the classification rules of the box census
 * (README.md, "Causes"), shared by the agent ({@link BoxCensus}) and the static scan ({@link Scan}).
 *
 * <p>A box is one of: {@code invokestatic Long.valueOf(J)}, {@code Double.valueOf(D)},
 * {@code eco.runtime.ElmChar.of(I)}, {@code Rt.boxInt(J)/boxFloat(D)/boxChar(I)}, or the constructors
 * {@code new Long(J)}/{@code new Double(D)}. Autoboxing compiles to {@code valueOf}, so it is seen too.
 * Not counted: {@code Integer} and other JDK boxes (never an Elm value), the bodies of {@code ElmChar}
 * and of {@code Rt.boxInt/boxFloat/boxChar} (their call sites are counted instead), boxes made inside
 * JDK code (a {@code MethodHandle.asType} conversion, a lambda's generated bridge).
 *
 * <p>The cause of a box is decided by rule, in this order:
 * <ul>
 *   <li>{@code S1 shape-get}: the generic accessor {@code get(I)} or {@code head()} of a shape class
 *       (generated {@code eco/program/shapes/*} or the runtime families {@code eco/runtime/shape/*});
 *       {@code S3 shape-other}: any other method of a generated shape class.
 *   <li>generated code ({@code eco/program/**}): by where the boxed value goes, found by simulating the
 *       operand stack after the box until something consumes it (a store to a local is followed to the
 *       local's next load; an {@code aastore} to the next call taking an {@code Object[]}):
 *       {@code W3 wide-apply} (an element of the {@code Object[]} given to {@code Closure.apply}: an
 *       application of more than four arguments through the array convention, or of a signature with no
 *       typed entry from the generated {@code eco/program/Fn}'s default above four),
 *       {@code A1 apply-arg} (operand of a closure entry: {@code call1..4},
 *       {@code call_<sig>}, {@code sat}, or the program's {@code eco/program/Fn} entries and their static
 *       {@code boxed_<sig>}; also every box inside {@code eco/program/Fn}, whose entries box for the base
 *       {@code call<N>}), {@code E1 entry-result} (returned from a method of a generated closure class
 *       {@code eco/program/fn/**}: a boxed entry's result, a typed PAP's {@code heldValue}),
 *       {@code P1 pap-capture} (a capture boxed for a closure class's constructor: the wide array convention,
 *       or another {@code Closure} member), {@code K1 kernel-arg[K.m]}, {@code H1 hash} ({@code ValueHash}),
 *       {@code L1 listops-arg[m]} ({@code ListOps}/{@code ListBuilder}), {@code D1 dbg}
 *       ({@code Rt.dbg*}/{@code debugToString*}), {@code W1 wide-generic-construct} ({@code Rt.record/custom}:
 *       a layout over 125 slots), {@code C1 direct-call-arg}, {@code R1 return}, {@code J1 join},
 *       {@code G1 global}, {@code F1 heap-slot}, {@code O1 runtime-arg[C.m]}, {@code X1 ...} (not decided).
 *   <li>Java code (runtime and kernels): {@code KI <class>} when the box goes, by the same simulation,
 *       into a {@code java.util} map or set (a Java-internal table: handle ids, MVar ids) or into
 *       formatting ({@code String.format}, {@code StringBuilder.append(Object)}, {@code Formatter},
 *       {@code Objects.hash}); a deque or queue too ({@code ArrayDeque<Long>} work lists), but not a list
 *       (an {@code ArrayList} usually gathers Elm values); else {@code K3 kernel-wide-apply} in
 *       {@code ApplyArgs.boxJ/D/C} (the one boxing helper of kernels applying a callback of three or more
 *       arguments); else {@code W3 wide-apply} in {@code Closure.wideJ/D/C}; else {@code U1 under-application} in
 *       {@code Closure.holdJ/D/C} (a raw argument held by a generic {@code Pap}: a typed entry under-applying
 *       its closure); else {@code RC <class>} in the closure runtime ({@code eco/runtime/Closure*},
 *       {@code eco/runtime/closure/**}); {@code KJ <package.Class>} in a kernel ({@code eco/kernel/**});
 *       {@code RJ <Class>} elsewhere in the runtime.
 * </ul>
 * The {@code create(Object[])} factories of shapes unbox and are not counted.
 */
public final class Rules {
    private Rules() {}

    /** Box kinds. */
    public static final int INT = 0;
    public static final int FLOAT = 1;
    public static final int CHAR = 2;
    public static final String[] KIND_NAMES = {"Int", "Float", "Char"};

    /**
     * The box kind of an invoke, or -1 when it is not a counted box; {@code alloc[0]} is set when the box
     * always allocates (a constructor).
     */
    public static int boxKind(InvokeInstruction inv, boolean[] alloc) {
        String o = inv.owner().asInternalName();
        String n = inv.name().stringValue();
        String d = inv.type().stringValue();
        alloc[0] = false;
        switch (o) {
            case "java/lang/Long":
                if (n.equals("valueOf") && d.equals("(J)Ljava/lang/Long;")) {
                    return INT;
                }
                if (n.equals("<init>") && d.equals("(J)V")) {
                    alloc[0] = true;
                    return INT;
                }
                return -1;
            case "java/lang/Double":
                if (n.equals("valueOf") && d.equals("(D)Ljava/lang/Double;")) {
                    return FLOAT;
                }
                if (n.equals("<init>") && d.equals("(D)V")) {
                    alloc[0] = true;
                    return FLOAT;
                }
                return -1;
            case "eco/runtime/ElmChar":
                return n.equals("of") && d.equals("(I)Leco/runtime/ElmChar;") ? CHAR : -1;
            case "eco/runtime/Rt":
                return switch (n) {
                    case "boxInt" -> d.equals("(J)Ljava/lang/Object;") ? INT : -1;
                    case "boxFloat" -> d.equals("(D)Ljava/lang/Object;") ? FLOAT : -1;
                    case "boxChar" -> d.equals("(I)Ljava/lang/Object;") ? CHAR : -1;
                    default -> -1;
                };
            default:
                return -1;
        }
    }

    /** Whether boxes in this method are not counted (they are counted at its call sites). */
    public static boolean exempt(String cls, String method) {
        return cls.equals("eco/runtime/ElmChar")
                || (cls.equals("eco/runtime/Rt") && (method.equals("boxInt") || method.equals("boxFloat") || method.equals("boxChar")));
    }

    /** The boxed-path entry points counted as events (option {@code events}), or null. */
    public static String eventOf(InvokeInstruction inv) {
        String o = inv.owner().asInternalName();
        String n = inv.name().stringValue();
        String d = inv.type().stringValue();
        if (o.equals("eco/runtime/Closure") && n.equals("apply")) {
            return "Closure." + n;
        }
        if (o.equals("eco/program/Fn") && n.startsWith("boxed_")) {
            return "Fn.boxed";
        }
        if ((o.equals("eco/runtime/Shapes") || o.equals("eco/runtime/Rt"))
                && (n.equals("record") || n.equals("custom") || n.equals("tuple2") || n.equals("tuple3")
                    || (n.equals("cons") && d.startsWith("(Ljava/lang/Object;")))) {
            return o.substring(o.lastIndexOf('/') + 1) + "." + n;
        }
        if (n.equals("get") && d.equals("(I)Ljava/lang/Object;")
                && (o.startsWith("eco/program/shapes/") || o.startsWith("eco/runtime/"))) {
            return "shape.get";
        }
        if (o.equals("eco/runtime/ListOps")) {
            return "ListOps." + n;
        }
        return null;
    }

    // ------------------------------------------------------------------------------------------ causes

    /** The cause of the box at {@code els[at]} in method {@code method} of class {@code cls} (internal name). */
    public static String cause(String cls, String method, List<CodeElement> els, int at) {
        boolean progShape = cls.startsWith("eco/program/shapes/");
        if (progShape || cls.startsWith("eco/runtime/shape/")) {
            if (method.equals("get") || method.equals("head")) {
                return "S1 shape-get";
            }
            if (progShape) {
                return "S3 shape-other";
            }
            return "RJ " + runtimeName(cls);
        }
        if (cls.startsWith("eco/program/fn/") && method.equals("sat")) {
            // The array convention's entry (a stage of more than four, applied through one Object[]):
            // its boxed arguments arrive boxed, its result leaves boxed.
            return "W3 wide-apply";
        }
        if (cls.startsWith("eco/program/")) {
            return generated(cls.startsWith("eco/program/fn/"), els, at, 0);
        }
        Instruction c = consumer(els, at, 0);
        if (c != null && javaInternal(c)) {
            return "KI " + javaName(cls);
        }
        if (cls.equals("eco/runtime/ApplyArgs") && method.startsWith("box")) {
            // The one boxing helper of kernels applying a callback of three or more arguments (K3).
            return "K3 kernel-wide-apply";
        }
        if (cls.equals("eco/runtime/Closure") && method.startsWith("wide")) {
            return "W3 wide-apply";
        }
        if (cls.equals("eco/runtime/Closure") && method.startsWith("hold")) {
            return "U1 under-application";
        }
        if (cls.startsWith("eco/runtime/Closure") || cls.startsWith("eco/runtime/closure/")) {
            return "RC " + runtimeName(cls);
        }
        return (cls.startsWith("eco/kernel/") ? "KJ " : "RJ ") + javaName(cls);
    }

    /** {@code eco/kernel/elm/bytes/Reads} -> {@code elm.bytes.Reads}; {@code eco/runtime/Printer} -> {@code Printer}. */
    public static String javaName(String cls) {
        if (cls.startsWith("eco/kernel/")) {
            return cls.substring("eco/kernel/".length()).replace('/', '.');
        }
        return runtimeName(cls);
    }

    static String runtimeName(String cls) {
        return cls.startsWith("eco/runtime/") ? cls.substring("eco/runtime/".length()).replace('/', '.') : cls.replace('/', '.');
    }

    private static final Pattern TABLE_OWNER = Pattern.compile("^java/util/(concurrent/)?[A-Za-z]*(Map|Set|Deque|Queue)(\\$.*)?$");

    /** A consumer that makes the box a Java-internal value: a map or set, or formatting. */
    static boolean javaInternal(Instruction c) {
        if (!(c instanceof InvokeInstruction inv)) {
            return false;
        }
        String o = inv.owner().asInternalName();
        String n = inv.name().stringValue();
        if (TABLE_OWNER.matcher(o).matches()) {
            return true;
        }
        return (o.equals("java/lang/String") && (n.equals("format") || n.equals("valueOf")))
                || (o.equals("java/lang/StringBuilder") && n.equals("append"))
                || o.equals("java/util/Formatter")
                || (o.equals("java/io/PrintStream") && (n.equals("printf") || n.equals("format")))
                || (o.equals("java/util/Objects") && n.equals("hash"));
    }

    /** The instruction that consumes the value pushed by {@code els[at]} (following stores to the next load), or null. */
    static Instruction consumer(List<CodeElement> els, int at, int hops) {
        int depth = 1;
        for (int j = at + 1; j < els.size() && j < at + 400; j++) {
            if (!(els.get(j) instanceof Instruction ins)) {
                continue;
            }
            int[] pp = popPush(ins);
            if (pp == null) {
                return null;
            }
            if (pp[0] >= depth) {
                if (ins instanceof StoreInstruction st && hops < 4) {
                    for (int k = j + 1; k < els.size(); k++) {
                        if (els.get(k) instanceof LoadInstruction ld && ld.slot() == st.slot()) {
                            return consumer(els, k, hops + 1);
                        }
                    }
                    return ins;
                }
                if (ins instanceof ArrayStoreInstruction) {
                    InvokeInstruction inv = nextArrayCall(els, j);
                    if (inv != null) {
                        return inv;
                    }
                }
                return ins;
            }
            depth = depth - pp[0] + pp[1];
        }
        return null;
    }

    /** The cause of a box in generated code (design_docs/jvm-backend/values-and-shapes.md §8, on stack-form bytecode). */
    static String generated(boolean entry, List<CodeElement> els, int at, int hops) {
        int depth = 1;
        for (int j = at + 1; j < els.size() && j < at + 400; j++) {
            if (!(els.get(j) instanceof Instruction ins)) {
                continue;
            }
            int[] pp = popPush(ins);
            if (pp == null) {
                return "X1 unknown-after:" + ins.opcode();
            }
            if (pp[0] >= depth) {
                if (ins instanceof StoreInstruction st && hops < 4) {
                    for (int k = j + 1; k < els.size(); k++) {
                        if (els.get(k) instanceof LoadInstruction ld && ld.slot() == st.slot()) {
                            return generated(entry, els, k, hops + 1);
                        }
                    }
                }
                return generatedConsumer(ins, entry, els, j);
            }
            depth = depth - pp[0] + pp[1];
        }
        return "X1 not-consumed";
    }

    static String generatedConsumer(Instruction ins, boolean entry, List<CodeElement> els, int j) {
        if (ins instanceof ReturnInstruction) {
            return entry ? "E1 entry-result" : "R1 return";
        }
        if (ins instanceof BranchInstruction) {
            return "J1 join";
        }
        if (ins instanceof StoreInstruction) {
            return "J1 local";
        }
        if (ins instanceof FieldInstruction f) {
            return f.opcode() == Opcode.PUTSTATIC ? "G1 global" : "F1 heap-slot";
        }
        if (ins instanceof ArrayStoreInstruction) {
            InvokeInstruction inv = nextArrayCall(els, j);
            return inv != null ? invokeCause(inv) : "X1 aastore-unknown";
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
        if (o.equals("eco/runtime/Closure") && n.equals("apply")) {
            return "W3 wide-apply";
        }
        if (o.equals("eco/runtime/Closure") || o.startsWith("eco/runtime/closure/") || o.equals("eco/program/Fn")) {
            return n.startsWith("apply") || n.startsWith("call") || n.startsWith("sat") || n.startsWith("boxed_")
                    ? "A1 apply-arg" : "P1 pap-capture";
        }
        if (o.startsWith("eco/program/fn/")) {
            return n.equals("<init>") ? "P1 pap-capture" : "A1 apply-arg";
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

    private static List<CodeElement> nextFor;
    private static int[] next;

    /**
     * The first call after {@code els[j]} that takes an {@code Object[]} (the consumer of an array filled by
     * {@code aastore}s, however long: a wide layout fills thousands of slots), or null; one backward pass per
     * method, cached for the method being classified.
     */
    static synchronized InvokeInstruction nextArrayCall(List<CodeElement> els, int j) {
        if (nextFor != els) {
            int[] n = new int[els.size() + 1];
            n[els.size()] = -1;
            for (int k = els.size() - 1; k >= 0; k--) {
                n[k] = els.get(k) instanceof InvokeInstruction inv && inv.type().stringValue().contains("[Ljava/lang/Object;")
                        ? k : n[k + 1];
            }
            next = n;
            nextFor = els;
        }
        int k = next[j + 1];
        return k < 0 ? null : (InvokeInstruction) els.get(k);
    }

    /** {pops, pushes} in values (a long or double counts as one value), or null for an instruction not modelled. */
    static int[] popPush(Instruction ins) {
        if (ins instanceof InvokeInstruction inv) {
            MethodTypeDesc t = inv.typeSymbol();
            int pops = t.parameterCount() + (inv.opcode() == Opcode.INVOKESTATIC ? 0 : 1);
            int push = t.returnType().descriptorString().equals("V") ? 0 : 1;
            return new int[] {pops, push};
        }
        if (ins instanceof InvokeDynamicInstruction indy) {
            MethodTypeDesc t = indy.typeSymbol();
            return new int[] {t.parameterCount(), t.returnType().descriptorString().equals("V") ? 0 : 1};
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
            case PUTFIELD, IF_ICMPEQ, IF_ICMPNE, IF_ICMPLT, IF_ICMPGE, IF_ICMPGT, IF_ICMPLE, IF_ACMPEQ, IF_ACMPNE:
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
                return null;   // POP2, DUP2*, DUP_X2: the count depends on the value's size
        }
    }
}
