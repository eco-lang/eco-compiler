package eco.kernel.elm;

import eco.kernel.elm.http.HttpKernel;
import eco.kernel.elm.http.HttpManager;
import eco.runtime.platform.Managers;
import eco.runtime.Custom;
import eco.runtime.NullCons;
import eco.runtime.Shapes;

/**
 * The elm/http kernel ({@code Elm_Kernel_Http_*}), a port of elm-kernel/src/http/HttpExports.cpp,
 * with its effect manager ({@link HttpManager}, HttpEffectManager.cpp) declared from this class's
 * static initialiser so that it takes the native place in the dispatch order (Time, Http, Task, Random).
 *
 * <h2>How the client is implemented</h2>
 *
 * Natively a request is performed by libcurl 7.88 on one worker thread ({@code HttpService}), and the
 * elm-http and eco-system tests pin libcurl's behaviour: what goes on the wire (an x-www-form-urlencoded
 * Content-Type on a body without one, {@code Content-Length: 0} on an empty POST, PUT or PATCH, a GET
 * with a body sent as POST, "Name: " removing a header), which responses are followed (a 3xx with a
 * non-blank {@code Location:}, where a vertical tab is blank and {@code Location :} is not a Location),
 * the header lines every response contributes, the reason phrase, {@code CURL_CA_BUNDLE} and the proxy
 * variables with libcurl's precedence and {@code no_proxy} rules, the CONNECT answer hidden from the
 * header callback, and the error classes (timeout, bad URL, partial body). {@code java.net.http} differs
 * in each of these (restricted headers, strict header parsing, its own redirect policy, no reason
 * phrase, no proxy or CA variables, h2c upgrade attempts) and gives no access to the raw header lines.
 * So the client is a hand-written HTTP/1.1 client over {@code Socket}/{@code SSLSocket},
 * {@link eco.kernel.system.io.httpclient.CurlEasy}, that reproduces the libcurl easy handle with the options
 * the native code sets; {@link eco.kernel.elm.http.HttpService} ports the worker and
 * {@link HttpKernel} the kernel around it, function by function. The same client serves eco/system's
 * {@code Http.Stream} ({@code eco.kernel.system.HttpStream}). Its documented divergences (no HTTP/2, no
 * brotli or zstd, no connection reuse, only http and https URLs) are listed on {@code CurlEasy}.
 */
public final class Http {
    private Http() {}

    static {
        Managers.registerBuiltin(HttpManager.HOME, HttpManager::new);
    }

    /** {@code emptyBody : Body}: constructor 0 with no fields. */
    public static Object emptyBody() {
        return NullCons.of(0);
    }

    /** {@code pair : a -> b -> c}: every body and multipart part, [first, second]. */
    public static Object pair(Object a, Object b) {
        return Shapes.custom(1, a, b);
    }

    /** {@code toTask : router -> (a -> Task x b) -> Request -> Task x b}, with no spawn ticket. */
    public static Object toTask(Object router, Object resultToTask, Object request) {
        return HttpKernel.makeTaskForElm(router, resultToTask, request);
    }

    /** {@code expect : String -> (a -> body) -> (Response body -> b) -> Expect b}. */
    public static Object expect(Object type, Object toBody, Object toValue) {
        return Shapes.custom(0, type, toBody, toValue);
    }

    /** {@code mapExpect : (a -> b) -> Expect a -> Expect b}. */
    public static Object mapExpect(Object f, Object expect) {
        return HttpKernel.mapExpectForElm(f, expect);
    }

    /** {@code bytesToBlob mime bytes}: a blob of [bytes, mime]. */
    public static Object bytesToBlob(Object mimeType, Object bytes) {
        return Shapes.custom(3, bytes, mimeType);
    }

    /** {@code toDataView}: the body of a Bytes expect is already Bytes. */
    public static Object toDataView(Object bytes) {
        return bytes;
    }

    /** {@code toFormData : List Part -> body}: a form of [parts]. */
    public static Object toFormData(Object parts) {
        return Shapes.custom(2, new Object[] {parts});
    }
}
