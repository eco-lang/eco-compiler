import java.lang.classfile.ClassFile;
import java.lang.classfile.MethodModel;
import java.lang.constant.ClassDesc;
import java.lang.constant.MethodTypeDesc;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Map;

/**
 * Rewrites the bodies of named static (Object)Object methods of a class to
 * {@code return <target>.<newName>(arg0)}. Usage: Patch in.class out.class target/Class m1=new1 m2=new2 ...
 */
public final class Patch {
    public static void main(String[] args) throws Exception {
        byte[] in = Files.readAllBytes(Path.of(args[0]));
        ClassDesc target = ClassDesc.ofInternalName(args[2]);
        Map<String, String> map = new java.util.HashMap<>();
        for (int i = 3; i < args.length; i++) {
            String[] kv = args[i].split("=", 2);
            map.put(kv[0], kv[1]);
        }
        ClassFile cf = ClassFile.of();
        var model = cf.parse(in);
        int[] hits = {0};
        // Simpler: rebuild the selected methods from scratch.
        byte[] out = cf.transformClass(model, (cb, ce) -> {
            if (ce instanceof MethodModel m && map.containsKey(m.methodName().stringValue())) {
                String newName = map.get(m.methodName().stringValue());
                MethodTypeDesc desc = m.methodTypeSymbol();
                cb.withMethodBody(m.methodName().stringValue(), desc, m.flags().flagsMask(), code -> {
                    int slot = 0;
                    for (var pt : desc.parameterList()) {
                        var tk = java.lang.classfile.TypeKind.from(pt);
                        code.loadLocal(tk, slot);
                        slot += tk.slotSize();
                    }
                    code.invokestatic(target, newName, desc);
                    code.return_(java.lang.classfile.TypeKind.from(desc.returnType()));
                });
                hits[0]++;
            } else {
                cb.with(ce);
            }
        });
        if (hits[0] != map.size()) {
            throw new IllegalStateException("patched " + hits[0] + " of " + map.size());
        }
        Files.write(Path.of(args[1]), out);
        System.out.println("patched " + hits[0] + " methods");
    }
}
