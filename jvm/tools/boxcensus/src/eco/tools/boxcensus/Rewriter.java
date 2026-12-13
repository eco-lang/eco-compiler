package eco.tools.boxcensus;

import java.lang.classfile.ClassFile;
import java.lang.classfile.ClassHierarchyResolver;
import java.lang.classfile.ClassModel;
import java.lang.classfile.CodeElement;
import java.lang.classfile.CodeModel;
import java.lang.classfile.CodeTransform;
import java.lang.classfile.MethodModel;
import java.lang.classfile.MethodTransform;
import java.lang.classfile.instruction.InvokeInstruction;
import java.lang.classfile.instruction.LineNumber;
import java.lang.constant.ClassDesc;
import java.lang.constant.MethodTypeDesc;
import java.lang.instrument.ClassFileTransformer;
import java.security.ProtectionDomain;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * The agent's class rewriter: in every class under {@code eco/} (except this tool's own), inserts before
 * each box ({@link Rules#boxKind}) a call of a {@link BoxCensus} counter that takes the primitive on top
 * of the stack and hands it back, with the site's id; before each {@code Runtime.halt} a call of
 * {@link BoxCensus#atExit}; and, with {@code events}, a counting call before each boxed-path entry point.
 * Each site's cause ({@link Rules#cause}) and allow-list entry are decided here, once.
 */
final class Rewriter implements ClassFileTransformer {
    private static final ClassDesc ME = ClassDesc.of("eco.tools.boxcensus.BoxCensus");

    private final boolean forbid;
    private final AllowList allow;
    private final boolean events;

    Rewriter(boolean forbid, AllowList allow, boolean events) {
        this.forbid = forbid;
        this.allow = allow;
        this.events = events;
    }

    @Override
    public byte[] transform(ClassLoader loader, String name, Class<?> cls, ProtectionDomain pd, byte[] bytes) {
        if (name == null || !name.startsWith("eco/") || name.startsWith("eco/tools/")) {
            return null;
        }
        try {
            return rewrite(loader, name, bytes);
        } catch (RuntimeException | LinkageError e) {
            System.err.println("eco box census: cannot rewrite " + name + ": " + e);
            return null;
        }
    }

    private static boolean isHalt(InvokeInstruction inv) {
        return inv.owner().asInternalName().equals("java/lang/Runtime") && inv.name().stringValue().equals("halt");
    }

    private boolean interesting(String cname, MethodModel mm, CodeElement e, boolean[] alloc) {
        if (!(e instanceof InvokeInstruction inv)) {
            return false;
        }
        return (Rules.boxKind(inv, alloc) >= 0 && !Rules.exempt(cname, mm.methodName().stringValue()))
                || isHalt(inv) || (events && Rules.eventOf(inv) != null);
    }

    byte[] rewrite(ClassLoader loader, String cname, byte[] bytes) {
        ClassLoader l = loader == null ? ClassLoader.getSystemClassLoader() : loader;
        ClassHierarchyResolver res = ClassHierarchyResolver.defaultResolver()
                .orElse(ClassHierarchyResolver.ofResourceParsing(l))
                .orElse(ClassHierarchyResolver.ofClassLoading(l));
        ClassFile cf = ClassFile.of(ClassFile.ClassHierarchyResolverOption.of(res));
        ClassModel cm = cf.parse(bytes);
        boolean any = false;
        boolean[] alloc = new boolean[1];
        for (MethodModel mm : cm.methods()) {
            if (mm.code().isEmpty()) {
                continue;
            }
            for (CodeElement e : mm.code().get()) {
                if (interesting(cname, mm, e, alloc)) {
                    any = true;
                    break;
                }
            }
            if (any) {
                break;
            }
        }
        if (!any) {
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

    /** Per element index: what to insert before it ({counter name, descriptor, site}). */
    private record Plan(String method, String desc, int site) {}

    private CodeTransform codeTransform(String cname, MethodModel mm) {
        CodeModel code = mm.code().get();
        List<CodeElement> els = code.elementList();
        String mname = mm.methodName().stringValue();
        Map<Integer, Plan> plan = new HashMap<>();
        boolean[] alloc = new boolean[1];
        int line = 0;
        for (int i = 0; i < els.size(); i++) {
            CodeElement el = els.get(i);
            if (el instanceof LineNumber ln) {
                line = ln.line();
                continue;
            }
            if (!(el instanceof InvokeInstruction inv)) {
                continue;
            }
            int kind = Rules.boxKind(inv, alloc);
            if (kind >= 0 && !Rules.exempt(cname, mname)) {
                String cause = Rules.cause(cname, mname, els, i);
                String allowedBy = allow.allows(cause, cname, mname);
                String o = inv.owner().asInternalName();
                String target = o.substring(o.lastIndexOf('/') + 1) + "." + inv.name().stringValue();
                int site = BoxCensus.register(new BoxCensus.Site(kind, cause, cname, mname, line, target, allowedBy));
                boolean bad = forbid && allowedBy == null;
                String m;
                String d;
                switch (kind) {
                    case Rules.INT -> {
                        m = bad ? "jf" : alloc[0] ? "ja" : "j";
                        d = "(JI)J";
                    }
                    case Rules.FLOAT -> {
                        m = bad ? "df" : "d";
                        d = "(DI)D";
                    }
                    default -> {
                        m = bad ? "cf" : "c";
                        d = "(II)I";
                    }
                }
                plan.put(i, new Plan(m, d, site));
            } else if (isHalt(inv)) {
                plan.put(i, new Plan("atExit", "()V", -1));
            } else if (events) {
                String ev = Rules.eventOf(inv);
                if (ev != null) {
                    int site = BoxCensus.register(new BoxCensus.Site(BoxCensus.EVENT, ev, cname, mname, line, ev, null));
                    plan.put(i, new Plan("e", "(I)V", site));
                }
            }
        }
        int[] idx = {0};
        return (b, e) -> {
            Plan p = plan.get(idx[0]++);
            if (p != null) {
                if (p.site >= 0) {
                    b.loadConstant(p.site);
                }
                b.invokestatic(ME, p.method, MethodTypeDesc.ofDescriptor(p.desc));
            }
            b.with(e);
        };
    }
}
