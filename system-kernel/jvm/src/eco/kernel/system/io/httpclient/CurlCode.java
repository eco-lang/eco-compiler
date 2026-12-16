package eco.kernel.system.io.httpclient;

/**
 * The libcurl result codes the native HTTP clients act on, with libcurl 7.88's numbers and its
 * {@code curl_easy_strerror} texts (lib/strerror.c). The native kernels map these to Elm outcomes
 * (runtime/src/platform/HttpService.cpp:320-336, HttpTransfer.cpp:497-499 and 620-627), and the
 * streaming client puts the error buffer's text into a body read failure ("network error: " + text,
 * HttpTransfer.cpp:597-599), so the codes and the messages {@link CurlEasy} writes follow curl's.
 */
public enum CurlCode {
    OK(0, "No error"),
    UNSUPPORTED_PROTOCOL(1, "Unsupported protocol"),
    FAILED_INIT(2, "Failed initialization"),
    URL_MALFORMAT(3, "URL using bad/illegal format or missing URL"),
    COULDNT_RESOLVE_PROXY(5, "Couldn't resolve proxy name"),
    COULDNT_RESOLVE_HOST(6, "Couldn't resolve host name"),
    COULDNT_CONNECT(7, "Couldn't connect to server"),
    WEIRD_SERVER_REPLY(8, "Weird server reply"),
    PARTIAL_FILE(18, "Transferred a partial file"),
    WRITE_ERROR(23, "Failed writing received data to disk/application"),
    READ_ERROR(26, "Failed to open/read local data from file/application"),
    OPERATION_TIMEDOUT(28, "Timeout was reached"),
    ABORTED_BY_CALLBACK(42, "Operation was aborted by an application callback"),
    TOO_MANY_REDIRECTS(47, "Number of redirects hit maximum amount"),
    GOT_NOTHING(52, "Server returned nothing (no headers, no data)"),
    SEND_ERROR(55, "Failed sending data to the peer"),
    RECV_ERROR(56, "Failure when receiving data from the peer"),
    PEER_FAILED_VERIFICATION(60, "SSL peer certificate or SSH remote key was not OK"),
    BAD_CONTENT_ENCODING(61, "Unrecognized or bad HTTP Content or Transfer-Encoding"),
    SEND_FAIL_REWIND(65, "Send failed since rewinding of the data stream failed"),
    SSL_CACERT_BADFILE(77, "Problem with the SSL CA cert (path? access rights?)"),
    SSL_CONNECT_ERROR(35, "SSL connect error");

    /** libcurl's number for the code. */
    public final int number;
    /** {@code curl_easy_strerror}'s text. */
    public final String text;

    CurlCode(int number, String text) {
        this.number = number;
        this.text = text;
    }
}
