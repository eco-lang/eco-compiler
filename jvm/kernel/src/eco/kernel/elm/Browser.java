package eco.kernel.elm;

import eco.kernel.platform.Tasks;
import eco.runtime.Rt;
import eco.runtime.Shapes;

/**
 * The elm/browser kernel ({@code Elm_Kernel_Browser_*}), a port of
 * elm-kernel-cpp/src/browser/BrowserExports.cpp:1-140. Natively there is no DOM, navigation or
 * animation frame: {@code element}, {@code document} and {@code application} pass their argument
 * through; the kernels behind the {@code Browser.Dom} Tasks that can fail ({@code getViewportOf},
 * {@code setViewportOf}, {@code getElement}, {@code call} for focus/blur) return a Task failing with
 * {@code NotFound id}; every other one ends the program with
 * {@code <Elm function> is not supported natively} and exit status 1
 * ({@link File#unsupportedNatively}). The Debugger half of the C++ file is {@link Debugger}.
 *
 * <p>Descriptors are the compiler's declarations. elm/browser applies {@code rAF}, {@code now} and
 * {@code visibilityInfo} to {@code ()}, where the C++ declares no parameter, so both forms exist.
 */
public final class Browser {
    private Browser() {}

    /**
     * {@code notFound} (BrowserExports.cpp:23-29): a Task failing with {@code Browser.Dom.NotFound id},
     * constructor 0 with the String {@code id} in its one field.
     */
    private static Object notFound(Object id) {
        return Tasks.fail(Shapes.custom(0, new Object[] {id}));
    }

    /** BrowserExports.cpp:33-35: the argument unchanged. */
    public static Object element(Object impl) {
        return impl;
    }

    /** BrowserExports.cpp:37-39. */
    public static Object document(Object impl) {
        return impl;
    }

    /** BrowserExports.cpp:41-43. */
    public static Object application(Object impl) {
        return impl;
    }

    /** BrowserExports.cpp:45-48. */
    public static Object load(Object url) {
        throw File.unsupportedNatively("Browser.Navigation.load");
    }

    /** BrowserExports.cpp:50-53. */
    public static Object reload(Object skipCache) {
        throw File.unsupportedNatively("Browser.Navigation.reload");
    }

    /** BrowserExports.cpp:55-59. */
    public static Object pushUrl(Object key, Object url) {
        throw File.unsupportedNatively("Browser.Navigation.pushUrl");
    }

    /** BrowserExports.cpp:61-65. */
    public static Object replaceUrl(Object key, Object url) {
        throw File.unsupportedNatively("Browser.Navigation.replaceUrl");
    }

    /** BrowserExports.cpp:67-71. */
    public static Object go(Object key, long steps) {
        throw File.unsupportedNatively("Browser.Navigation.back/forward");
    }

    /** BrowserExports.cpp:73-75. */
    public static Object getViewport() {
        throw File.unsupportedNatively("Browser.Dom.getViewport");
    }

    /** BrowserExports.cpp:77-79: fails with {@code NotFound id}. */
    public static Object getViewportOf(Object id) {
        return notFound(id);
    }

    /** BrowserExports.cpp:81-85. */
    public static Object setViewport(double x, double y) {
        throw File.unsupportedNatively("Browser.Dom.setViewport");
    }

    /** BrowserExports.cpp:87-91: fails with {@code NotFound id}. */
    public static Object setViewportOf(Object id, double x, double y) {
        return notFound(id);
    }

    /** BrowserExports.cpp:93-95: fails with {@code NotFound id}. */
    public static Object getElement(Object id) {
        return notFound(id);
    }

    /** BrowserExports.cpp:97-102. */
    public static Object on(Object node, Object eventName, Object handler) {
        throw File.unsupportedNatively("Browser.Events.on");
    }

    /** BrowserExports.cpp:104-108. */
    public static Object decodeEvent(Object decoder, Object event) {
        throw File.unsupportedNatively("Browser.Events.on");
    }

    /** BrowserExports.cpp:110-112. */
    public static Object doc() {
        throw File.unsupportedNatively("Browser.Events.on");
    }

    /** BrowserExports.cpp:114-116. */
    public static Object window() {
        throw File.unsupportedNatively("Browser.Events.on");
    }

    /** BrowserExports.cpp:118-121. */
    public static Object withWindow(Object closure) {
        throw File.unsupportedNatively("Browser.Dom.getViewport");
    }

    /** BrowserExports.cpp:123-125. */
    public static Object rAF() {
        throw File.unsupportedNatively("Browser.Events.onAnimationFrame");
    }

    /** BrowserExports.cpp:123-125, as elm/browser calls it ({@code rAF ()}). */
    public static Object rAF(Object unit) {
        throw File.unsupportedNatively("Browser.Events.onAnimationFrame");
    }

    /** BrowserExports.cpp:127-129. */
    public static Object now() {
        throw File.unsupportedNatively("Browser.Events.onAnimationFrame");
    }

    /** BrowserExports.cpp:127-129, as elm/browser calls it ({@code now ()}). */
    public static Object now(Object unit) {
        throw File.unsupportedNatively("Browser.Events.onAnimationFrame");
    }

    /** BrowserExports.cpp:131-133. */
    public static Object visibilityInfo() {
        throw File.unsupportedNatively("Browser.Events.onVisibilityChange");
    }

    /** BrowserExports.cpp:131-133, as elm/browser calls it ({@code visibilityInfo ()}). */
    public static Object visibilityInfo(Object unit) {
        throw File.unsupportedNatively("Browser.Events.onVisibilityChange");
    }

    /** BrowserExports.cpp:135-138: {@code focus}/{@code blur} fail with {@code NotFound id}. */
    public static Object call(Object functionName, Object id) {
        return notFound(id);
    }
}
