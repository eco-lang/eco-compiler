package kernel.support;

import eco.kernel.elm.Debug;
import eco.runtime.EcoMain;
import eco.runtime.Rt;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;

/** Little programs DebugTest runs in a child JVM, one per scenario name (not a self-test). */
public final class KernelPrograms {
    private KernelPrograms() {}

    /** DebugTodoFunctionTest.elm: "before todo" logged, then Debug.todo "fn", nothing after, exit 1. */
    static Object todo() {
        System.out.print("out-before");
        Debug.log(Rt.fromJavaString("before todo"), Rt.fromJavaString("x"));
        Debug.todo(Rt.fromJavaString("fn"));
        Debug.log(Rt.fromJavaString("after todo"), Rt.fromJavaString("y"));
        return Rt.fromJavaString("done");
    }

    static Object todoInt() {
        long n = Debug.todo_Int(Rt.fromJavaString("boom é😀"));
        Debug.log(Rt.fromJavaString("after todo"), Long.valueOf(n));
        return Rt.fromJavaString("done");
    }

    static Object todoNul() {
        Debug.todo_Float(Rt.fromJavaString("cut\0here"));
        return Rt.fromJavaString("done");
    }

    static Object todoEmpty() {
        Debug.todo_Char(Rt.fromJavaString(""));
        return Rt.fromJavaString("done");
    }

    public static void main(String[] args) throws ReflectiveOperationException {
        MethodHandle h = MethodHandles.lookup().findStatic(KernelPrograms.class, args[0],
                MethodType.methodType(Object.class));
        EcoMain.run(h, new String[0]);
    }
}
