package eco.kernel.elm;

/**
 * elm/browser's debugger kernel ({@code Elm_Kernel_Debugger_*}), a port of the Debugger half of
 * elm-kernel-cpp/src/browser/BrowserExports.cpp (:146-185): natively there is no debugger, so every
 * function ends the program with {@code The Elm debugger (Debugger.<fn>) is not supported natively}
 * and exit status 1, except {@code unsafeCoerce}, which returns its argument. {@code upload} is called
 * with the popout argument by elm/browser's Elm code and has no argument in the C++ declaration, so
 * both forms exist.
 */
public final class Debugger {
    private Debugger() {}

    /** BrowserExports.cpp:146-149. */
    public static Object init(Object value) {
        throw File.unsupportedNatively("The Elm debugger (Debugger.init)");
    }

    /** BrowserExports.cpp:151-154. */
    public static Object isOpen(Object popout) {
        throw File.unsupportedNatively("The Elm debugger (Debugger.isOpen)");
    }

    /** BrowserExports.cpp:156-159. */
    public static Object open(Object popout) {
        throw File.unsupportedNatively("The Elm debugger (Debugger.open)");
    }

    /** BrowserExports.cpp:161-164. */
    public static Object scroll(Object popout) {
        throw File.unsupportedNatively("The Elm debugger (Debugger.scroll)");
    }

    /** BrowserExports.cpp:166-169. */
    public static Object messageToString(Object message) {
        throw File.unsupportedNatively("The Elm debugger (Debugger.messageToString)");
    }

    /** BrowserExports.cpp:171-175. */
    public static Object download(long historyLength, Object json) {
        throw File.unsupportedNatively("The Elm debugger (Debugger.download)");
    }

    /** BrowserExports.cpp:177-179. */
    public static Object upload() {
        throw File.unsupportedNatively("The Elm debugger (Debugger.upload)");
    }

    /** BrowserExports.cpp:177-179, as elm/browser calls it ({@code upload popout}). */
    public static Object upload(Object popout) {
        throw File.unsupportedNatively("The Elm debugger (Debugger.upload)");
    }

    /** BrowserExports.cpp:181-183: the argument unchanged. */
    public static Object unsafeCoerce(Object value) {
        return value;
    }
}
