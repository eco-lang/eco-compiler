package eco.kernel.explorations.webgl;

import eco.kernel.elm.VirtualDom;
import eco.runtime.Empty;
import eco.runtime.Rt;
import eco.runtime.Shapes;

/**
 * elm-explorations/webgl's {@code Elm.Kernel.WebGL}, the port of
 * elm-explorations-kernel/src/webgl/WebGLExports.cpp
 * (plans/eco-0.3.0-elm-explorations-08-webgl-kernel.md, decision D2 of the series).
 *
 * <p>Nothing renders on the JVM. {@link #shader} (the call monomorphization makes of a {@code [glsl| |]}
 * literal) and {@link #entity} build constructor-0 Customs of their arguments, which no kernel reads back;
 * {@link #toHtml} is an empty {@code canvas} element with the caller's facts ({@link VirtualDom#node}); the
 * fifteen {@code enable*} kernels, which only the package's JS kernel reaches, return unit. The behaviour is
 * that of WebGL.js (BSD-3-Clause, elm-explorations); the code is new, and its output equals the C++'s.
 */
public final class WebGL {
    private WebGL() {}

    /** {@code Elm.Kernel.WebGL.shader src attributes uniforms}: {@code Custom 0 [src, attributes, uniforms]}. */
    public static Object shader(Object src, Object attributes, Object uniforms) {
        return Shapes.custom(0, src, attributes, uniforms);
    }

    /** {@code WebGL.entityWith}: {@code Custom 0 [settings, vert, frag, mesh, uniforms]}. */
    public static Object entity(Object settings, Object vert, Object frag, Object mesh, Object uniforms) {
        return Shapes.custom(0, settings, vert, frag, mesh, uniforms);
    }

    /** {@code WebGL.toHtmlWith}: {@code VirtualDom.node "canvas" factList []}; options and entities unread. */
    public static Object toHtml(Object options, Object factList, Object entities) {
        return VirtualDom.node(Rt.fromJavaString("canvas"), factList, Empty.INSTANCE);
    }

    public static Object enableAlpha(Object ctx, Object option) {
        return Empty.INSTANCE;
    }

    public static Object enableDepth(Object ctx, Object option) {
        return Empty.INSTANCE;
    }

    public static Object enableStencil(Object ctx, Object option) {
        return Empty.INSTANCE;
    }

    public static Object enableAntialias(Object ctx, Object option) {
        return Empty.INSTANCE;
    }

    public static Object enableClearColor(Object ctx, Object option) {
        return Empty.INSTANCE;
    }

    public static Object enablePreserveDrawingBuffer(Object ctx, Object option) {
        return Empty.INSTANCE;
    }

    public static Object enableBlend(Object cache, Object setting) {
        return Empty.INSTANCE;
    }

    public static Object enableDepthTest(Object cache, Object setting) {
        return Empty.INSTANCE;
    }

    public static Object enableStencilTest(Object cache, Object setting) {
        return Empty.INSTANCE;
    }

    public static Object enableScissor(Object cache, Object setting) {
        return Empty.INSTANCE;
    }

    public static Object enableColorMask(Object cache, Object setting) {
        return Empty.INSTANCE;
    }

    public static Object enableCullFace(Object cache, Object setting) {
        return Empty.INSTANCE;
    }

    public static Object enablePolygonOffset(Object cache, Object setting) {
        return Empty.INSTANCE;
    }

    public static Object enableSampleCoverage(Object cache, Object setting) {
        return Empty.INSTANCE;
    }

    /** One parameter, as {@code WebGL.Internal.enableSetting} calls it. */
    public static Object enableSampleAlphaToCoverage(Object cache) {
        return Empty.INSTANCE;
    }
}
