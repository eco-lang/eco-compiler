import java.lang.classfile.*;
import java.lang.classfile.instruction.FieldInstruction;
import java.lang.constant.ClassDesc;
import java.lang.constant.ConstantDescs;
import java.lang.constant.MethodTypeDesc;
import java.io.*;
import java.nio.file.*;
import java.util.jar.*;
import java.util.zip.*;

/**
 * R4: rewrites a program jar so that every `getfield eco/runtime/Cons.tail` in the program's own classes
 * (eco/program/**) becomes `invokevirtual eco/runtime/Cons.tail()Ljava/lang/Object;` (same stack effect),
 * the one change eco-jvmc would need for a chunk view to be a Cons whose tail is computed on demand.
 * Usage: Rewrite IN.jar OUT.jar  (prints the number of rewritten instructions).
 */
public final class Rewrite {
    static int count = 0;
    static int ranges = 0;
    static boolean RANGE = false;
    public static void main(String[] args) throws Exception {
        RANGE = args.length > 2 && args[2].equals("range");
        ClassDesc cons = ClassDesc.of("eco.runtime.Cons");
        MethodTypeDesc tailDesc = MethodTypeDesc.of(ConstantDescs.CD_Object);
        var loader = new java.net.URLClassLoader(new java.net.URL[] {Path.of(args[0]).toUri().toURL()}, null);
        ClassFile cf = ClassFile.of(ClassFile.ClassHierarchyResolverOption.of(
                ClassHierarchyResolver.defaultResolver().orElse(ClassHierarchyResolver.ofResourceParsing(loader))));
        try (JarFile in = new JarFile(args[0]);
             JarOutputStream out = new JarOutputStream(new FileOutputStream(args[1]))) {
            var en = in.entries();
            while (en.hasMoreElements()) {
                JarEntry e = en.nextElement();
                byte[] b = in.getInputStream(e).readAllBytes();
                if (e.getName().startsWith("eco/program/") && e.getName().endsWith(".class")) {
                    ClassModel cm = cf.parse(b);
                    CodeTransform ct = (cb, el) -> {
                        if (el instanceof FieldInstruction fi && fi.opcode() == Opcode.GETFIELD
                                && fi.owner().asInternalName().equals("eco/runtime/Cons")
                                && fi.name().stringValue().equals("tail")) {
                            count++;
                            cb.invokevirtual(cons, "tail", tailDesc);
                        } else if (RANGE && el instanceof java.lang.classfile.instruction.InvokeInstruction ii
                                && ii.opcode() == Opcode.INVOKESTATIC && ii.name().stringValue().startsWith("List_range_$_")
                                && ii.typeSymbol().descriptorString().equals("(JJ)Ljava/lang/Object;")) {
                            ranges++;
                            cb.invokestatic(ClassDesc.of("eco.runtime.Chunks"), "range", ii.typeSymbol());
                        } else {
                            cb.with(el);
                        }
                    };
                    b = cf.transformClass(cm, ClassTransform.transformingMethodBodies(ct));
                }
                JarEntry o = new JarEntry(e.getName());
                out.putNextEntry(o);
                out.write(b);
                out.closeEntry();
            }
        }
        System.out.println("rewritten getfield Cons.tail: " + count + ", List.range calls: " + ranges);
    }
}
