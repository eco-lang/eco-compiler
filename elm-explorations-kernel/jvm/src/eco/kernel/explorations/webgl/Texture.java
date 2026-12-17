package eco.kernel.explorations.webgl;

import eco.runtime.DebugOutput;
import eco.runtime.EcoMain;
import eco.runtime.NullCons;
import eco.runtime.platform.Tasks;

/**
 * elm-explorations/webgl's {@code Elm.Kernel.Texture}, the port of
 * elm-explorations-kernel/src/webgl/TextureExports.cpp
 * (plans/eco-0.3.0-elm-explorations-08-webgl-kernel.md, decision D2 of the series).
 *
 * <p>{@link #load} returns a Task that fails with {@code LoadError}, a nullary constructor and so
 * {@code NullCons.of(0)}, never a Custom; it does no IO. {@link #size} cannot be reached (no
 * {@code Texture} value exists) and ends the program as the native {@code unsupportedNatively} does: the
 * three lines of the package-private {@code eco.kernel.elm.File.unsupportedNatively}.
 */
public final class Texture {
    private Texture() {}

    /** {@code load mag min hor vert flipY url}: {@code Task.fail LoadError}. */
    public static Object load(long mag, long min, long hor, long vert, Object flipY, Object url) {
        return Tasks.fail(NullCons.of(0));
    }

    /** {@code WebGL.Texture.size}: "WebGL.Texture.size is not supported natively", status 1. */
    public static Object size(Object texture) {
        DebugOutput.write("WebGL.Texture.size is not supported natively\n");
        throw EcoMain.terminate(1);
    }
}
