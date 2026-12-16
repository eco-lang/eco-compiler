package eco.kernel.system.io.ws;

import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.security.SecureRandom;
import java.util.ArrayList;
import java.util.Base64;
import java.util.List;

/**
 * The kernel side of the opening handshake (system-kernel/src/eco-system/WebSocket/WsHandshake.{hpp,cpp}):
 * the key and accept values, HTTP heads (find, parse, write) and the parking protocol {@link HoldProtocol}. The
 * Elm side decides what a head means; nothing here judges one.
 *
 * <p>Heads are handled as ISO-8859-1 strings, one char per byte, so that bytes pass through unchanged; header
 * lists are {@code List<String[]{name, value}>} in that form. {@link #fromElm} and {@link #toElmText} convert.
 */
public final class WsHandshake {
    private WsHandshake() {}

    private static final String GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    public static final int MAX_HEAD = 64 * 1024;
    private static final SecureRandom RANDOM = new SecureRandom();

    /** An Elm string's UTF-8 bytes as a one-char-per-byte string. */
    public static String fromElm(String s) {
        return new String(s.getBytes(StandardCharsets.UTF_8), StandardCharsets.ISO_8859_1);
    }

    /** The bytes of a one-char-per-byte string read as UTF-8 ({@code allocStringFromUTF8}). */
    public static String toElmText(String l1) {
        return new String(l1.getBytes(StandardCharsets.ISO_8859_1), StandardCharsets.UTF_8);
    }

    public static byte[] bytes(String l1) {
        return l1.getBytes(StandardCharsets.ISO_8859_1);
    }

    public static String l1(byte[] b, int off, int n) {
        return new String(b, off, n, StandardCharsets.ISO_8859_1);
    }

    // --- Key / accept -------------------------------------------------------------------------------

    /** {@code wsAcceptFor}: base64(SHA-1(key + GUID)). {@code key} in one-char-per-byte form. */
    public static String acceptFor(String key) {
        try {
            MessageDigest md = MessageDigest.getInstance("SHA-1");
            byte[] d = md.digest(bytes(key + GUID));
            return Base64.getEncoder().encodeToString(d);
        } catch (NoSuchAlgorithmException e) {
            throw new IllegalStateException(e);
        }
    }

    /** {@code wsRandomBytes}. */
    public static void randomBytes(byte[] out) {
        RANDOM.nextBytes(out);
    }

    /** {@code wsNewKey}: 16 random bytes in base64. */
    public static String newKey() {
        byte[] raw = new byte[16];
        randomBytes(raw);
        return Base64.getEncoder().encodeToString(raw);
    }

    // --- Heads ---------------------------------------------------------------------------------------

    /** {@code HttpHead}. */
    public static final class HttpHead {
        public String method = "", target = "", version = "";
        public int status;
        public String reasonPhrase = "";
        public final List<String[]> headers = new ArrayList<>();
    }

    private static boolean isTokenChar(char c) {
        if (c >= '0' && c <= '9') {
            return true;
        }
        if ((c | 0x20) >= 'a' && (c | 0x20) <= 'z') {
            return true;
        }
        return c != 0 && "!#$%&'*+-.^_`|~".indexOf(c) >= 0;
    }

    static boolean isToken(String s) {
        if (s.isEmpty()) {
            return false;
        }
        for (int i = 0; i < s.length(); i++) {
            if (!isTokenChar(s.charAt(i))) {
                return false;
            }
        }
        return true;
    }

    private static String trimOws(String s) {
        int a = 0, b = s.length();
        while (a < b && (s.charAt(a) == ' ' || s.charAt(a) == '\t')) {
            a++;
        }
        while (b > a && (s.charAt(b - 1) == ' ' || s.charAt(b - 1) == '\t')) {
            b--;
        }
        return s.substring(a, b);
    }

    private static List<String> headLines(String head) {
        List<String> lines = new ArrayList<>();
        int at = 0;
        while (at < head.length()) {
            int nl = head.indexOf('\n', at);
            if (nl < 0) {
                nl = head.length();
            }
            String line = head.substring(at, nl);
            if (!line.isEmpty() && line.charAt(line.length() - 1) == '\r') {
                line = line.substring(0, line.length() - 1);
            }
            at = nl + 1;
            if (line.isEmpty()) {
                break;
            }
            lines.add(line);
        }
        return lines;
    }

    private static String parseVersion(String v) {
        if (v.length() != 8 || !v.startsWith("HTTP/") || v.charAt(6) != '.') {
            return null;
        }
        if (v.charAt(5) < '0' || v.charAt(5) > '9' || v.charAt(7) < '0' || v.charAt(7) > '9') {
            return null;
        }
        return v.substring(5);
    }

    private static String parseFields(List<String> lines, List<String[]> out) {
        for (int i = 1; i < lines.size(); ++i) {
            String line = lines.get(i);
            if (line.charAt(0) == ' ' || line.charAt(0) == '\t') {
                return "obsolete line folding";
            }
            int colon = line.indexOf(':');
            if (colon < 0) {
                return "a header line without a colon";
            }
            String name = line.substring(0, colon);
            if (!isToken(name)) {
                return "an invalid header name";
            }
            String value = trimOws(line.substring(colon + 1));
            for (int k = 0; k < value.length(); k++) {
                char c = value.charAt(k);
                if ((c < 0x20 && c != '\t') || c == 0x7F) {
                    return "a control character in a header value";
                }
            }
            out.add(new String[] {name, value});
        }
        return null;
    }

    /** {@code httpHeadLength}: the head's length through its blank line, or 0. */
    public static int headLength(String buf) {
        int crlf = buf.indexOf("\r\n\r\n");
        int lf = buf.indexOf("\n\n");
        long a = crlf < 0 ? Long.MAX_VALUE : crlf + 4;
        long b = lf < 0 ? Long.MAX_VALUE : lf + 2;
        long end = Math.min(a, b);
        return end == Long.MAX_VALUE ? 0 : (int) end;
    }

    /** {@code parseRequestHead}: null on success, else why. */
    public static String parseRequestHead(String head, HttpHead out) {
        List<String> lines = headLines(head);
        if (lines.isEmpty()) {
            return "an empty request";
        }
        String rl = lines.get(0);
        int sp1 = rl.indexOf(' ');
        int sp2 = sp1 < 0 ? -1 : rl.indexOf(' ', sp1 + 1);
        if (sp2 < 0 || rl.indexOf(' ', sp2 + 1) >= 0) {
            return "an invalid request line";
        }
        String method = rl.substring(0, sp1);
        String target = rl.substring(sp1 + 1, sp2);
        String version = parseVersion(rl.substring(sp2 + 1));
        if (!isToken(method) || target.isEmpty() || version == null) {
            return "an invalid request line";
        }
        out.version = version;
        for (int i = 0; i < target.length(); i++) {
            char c = target.charAt(i);
            if (c <= 0x20 || c == 0x7F) {
                return "an invalid request target";
            }
        }
        out.method = method;
        out.target = target;
        return parseFields(lines, out.headers);
    }

    /** {@code parseResponseHead}: null on success, else why. */
    public static String parseResponseHead(String head, HttpHead out) {
        List<String> lines = headLines(head);
        if (lines.isEmpty()) {
            return "an empty response";
        }
        String sl = lines.get(0);
        String version = sl.length() < 12 ? null : parseVersion(sl.substring(0, 8));
        if (version == null || sl.charAt(8) != ' ') {
            return "an invalid status line";
        }
        out.version = version;
        int status = 0;
        for (int i = 9; i < 12; ++i) {
            char c = sl.charAt(i);
            if (c < '0' || c > '9') {
                return "an invalid status line";
            }
            status = status * 10 + (c - '0');
        }
        if (sl.length() > 12 && sl.charAt(12) != ' ') {
            return "an invalid status line";
        }
        out.status = status;
        out.reasonPhrase = sl.length() > 13 ? sl.substring(13) : "";
        return parseFields(lines, out.headers);
    }

    /** {@code httpHeaderValid}. */
    public static boolean headerValid(String name, String value) {
        if (!isToken(name)) {
            return false;
        }
        for (int i = 0; i < value.length(); i++) {
            char c = value.charAt(i);
            if (c == '\r' || c == '\n' || c == 0) {
                return false;
            }
        }
        return true;
    }

    private static void appendHeaders(StringBuilder out, List<String[]> headers, boolean skipFraming) {
        for (String[] h : headers) {
            if (!headerValid(h[0], h[1])) {
                continue;
            }
            if (skipFraming) {
                String n = lowerAscii(h[0]);
                if (n.equals("content-length") || n.equals("transfer-encoding") || n.equals("connection")) {
                    continue;
                }
            }
            out.append(h[0]).append(": ").append(h[1]).append("\r\n");
        }
    }

    static String lowerAscii(String s) {
        StringBuilder b = new StringBuilder(s.length());
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            b.append(c >= 'A' && c <= 'Z' ? (char) (c + 32) : c);
        }
        return b.toString();
    }

    /** {@code serializeRequest}. */
    public static String serializeRequest(String target, List<String[]> headers) {
        StringBuilder out = new StringBuilder("GET ").append(target).append(" HTTP/1.1\r\n");
        appendHeaders(out, headers, false);
        out.append("\r\n");
        return out.toString();
    }

    /** {@code serializeResponse}. {@code body} one char per byte. */
    public static String serializeResponse(int status, List<String[]> headers, boolean withBody, String body) {
        StringBuilder out = new StringBuilder("HTTP/1.1 ").append(status).append(' ').append(statusReason(status))
                .append("\r\n");
        appendHeaders(out, headers, withBody);
        if (withBody) {
            out.append("Content-Length: ").append(body.length()).append("\r\n");
            out.append("Connection: close\r\n\r\n");
            out.append(body);
        } else {
            out.append("\r\n");
        }
        return out.toString();
    }

    /** {@code httpStatusReason}. */
    public static String statusReason(int status) {
        switch (status) {
            case 101: return "Switching Protocols";
            case 200: return "OK";
            case 204: return "No Content";
            case 301: return "Moved Permanently";
            case 302: return "Found";
            case 307: return "Temporary Redirect";
            case 308: return "Permanent Redirect";
            case 400: return "Bad Request";
            case 401: return "Unauthorized";
            case 403: return "Forbidden";
            case 404: return "Not Found";
            case 405: return "Method Not Allowed";
            case 408: return "Request Timeout";
            case 409: return "Conflict";
            case 426: return "Upgrade Required";
            case 429: return "Too Many Requests";
            case 431: return "Request Header Fields Too Large";
            case 500: return "Internal Server Error";
            case 501: return "Not Implemented";
            case 503: return "Service Unavailable";
            default:
                if (status >= 100 && status < 200) {
                    return "Informational";
                }
                if (status >= 200 && status < 300) {
                    return "Success";
                }
                if (status >= 300 && status < 400) {
                    return "Redirection";
                }
                if (status >= 400 && status < 500) {
                    return "Client Error";
                }
                return "Server Error";
        }
    }

    /** {@code codeOfReason}: "read ECONNRESET" gives "ECONNRESET". */
    static String codeOfReason(String reason) {
        int sp = reason.indexOf(' ');
        return sp < 0 ? reason : reason.substring(sp + 1);
    }

    // --- HoldProtocol ---------------------------------------------------------------------------------

    /**
     * {@code HoldProtocol} (WsHandshake.hpp): a parked connection keeping every byte delivered to it. Made with a
     * {@code gone} callback it is in watch mode: it reads (up to {@link #WATCH_CAP}), and on the end of input or
     * an error runs {@code gone} and aborts the connection; {@code gone} also runs when it is aborted otherwise.
     */
    public static final class HoldProtocol implements WsConn.Protocol {
        public static final int WATCH_CAP = 1 << 20;
        private final java.io.ByteArrayOutputStream leftover = new java.io.ByteArrayOutputStream();
        private Runnable gone;

        public HoldProtocol() {}

        public HoldProtocol(Runnable gone) {
            this.gone = gone;
        }

        public byte[] takeLeftover() {
            byte[] b = leftover.toByteArray();
            leftover.reset();
            return b;
        }

        @Override
        public void onData(WsConn c, byte[] bytes) {
            leftover.write(bytes, 0, bytes.length);
        }

        @Override
        public void onEof(WsConn c) {
            goneNow(c);
        }

        @Override
        public void onError(WsConn c, int err, String code) {
            goneNow(c);
        }

        @Override
        public void onCloseAll(WsConn c) {
            fireGone();
        }

        @Override
        public boolean wantsRead() {
            return gone != null && leftover.size() < WATCH_CAP;
        }

        private void fireGone() {
            if (gone == null) {
                return;
            }
            Runnable g = gone;
            gone = null;
            g.run();
        }

        private void goneNow(WsConn c) {
            if (gone == null) {
                return;
            }
            fireGone();
            if (!c.aborted()) {
                c.abort();
            }
        }
    }
}
