package eco.kernel.elm;

import eco.runtime.DebugOutput;
import eco.runtime.EcoMain;

/**
 * The elm/file kernel ({@code Elm_Kernel_File_*}), a port of elm-kernel-cpp/src/file/FileExports.cpp.
 * Every function stands for a browser File operation with no native counterpart, none of whose Tasks
 * can fail, so each ends the program with {@code <Elm function> is not supported natively} and exit
 * status 1 ({@link #unsupportedNatively}); {@code makeBytesSafeForInternetExplorer} returns its
 * argument. Descriptors are those the compiler declares (File.size is an Int; File.lastModified a
 * {@code Posix} value; File.Download.url passes one argument).
 */
public final class File {
    private File() {}

    /**
     * {@code Elm::Kernel::unsupportedNatively} (elm-kernel-cpp/src/NotSupportedNatively.hpp:17-24):
     * writes {@code <elmFunction> is not supported natively} and a newline where {@code eco_output_text}
     * writes (the capture buffer, else stderr: {@link DebugOutput#write}), then ends the process with
     * status 1 as {@code eco_terminate_process} does ({@link EcoMain#terminate}: stdout and stderr
     * flushed). Never returns. Shared by the Browser and Debugger kernels.
     */
    static Error unsupportedNatively(java.lang.String elmFunction) {
        DebugOutput.write(elmFunction + " is not supported natively\n");
        throw EcoMain.terminate(1);
    }

    /** FileExports.cpp:17-19. */
    public static Object decoder() {
        throw unsupportedNatively("File.decoder");
    }

    /** FileExports.cpp:21-24. */
    public static Object name(Object file) {
        throw unsupportedNatively("File.name");
    }

    /** FileExports.cpp:26-29. */
    public static Object mime(Object file) {
        throw unsupportedNatively("File.mime");
    }

    /** FileExports.cpp:31-34. */
    public static long size(Object file) {
        throw unsupportedNatively("File.size");
    }

    /** FileExports.cpp:36-39 (declared {@code (!eco.value) -> !eco.value}: the result is a {@code Posix}). */
    public static Object lastModified(Object file) {
        throw unsupportedNatively("File.lastModified");
    }

    /** FileExports.cpp:41-44. */
    public static Object toString(Object file) {
        throw unsupportedNatively("File.toString");
    }

    /** FileExports.cpp:46-49. */
    public static Object toBytes(Object file) {
        throw unsupportedNatively("File.toBytes");
    }

    /** FileExports.cpp:51-54. */
    public static Object toUrl(Object file) {
        throw unsupportedNatively("File.toUrl");
    }

    /** FileExports.cpp:56-61. */
    public static Object download(Object name, Object mime, Object content) {
        throw unsupportedNatively("File.Download.string/bytes");
    }

    /** FileExports.cpp:63-67; the compiler passes the one argument {@code File.Download.url} gives. */
    public static Object downloadUrl(Object url) {
        throw unsupportedNatively("File.Download.url");
    }

    /** FileExports.cpp:63-67, with the two arguments the C++ declaration names. */
    public static Object downloadUrl(Object name, Object url) {
        throw unsupportedNatively("File.Download.url");
    }

    /** FileExports.cpp:69-72. */
    public static Object uploadOne(Object mimes) {
        throw unsupportedNatively("File.Select.file");
    }

    /** FileExports.cpp:74-77. */
    public static Object uploadOneOrMore(Object mimes) {
        throw unsupportedNatively("File.Select.files");
    }

    /** FileExports.cpp:79-81: the argument unchanged. */
    public static Object makeBytesSafeForInternetExplorer(Object bytes) {
        return bytes;
    }
}
