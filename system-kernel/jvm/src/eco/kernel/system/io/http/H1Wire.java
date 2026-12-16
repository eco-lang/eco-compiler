package eco.kernel.system.io.http;

import java.io.ByteArrayOutputStream;
import java.nio.charset.StandardCharsets;
import java.time.ZoneOffset;
import java.time.ZonedDateTime;
import java.time.format.DateTimeFormatter;
import java.util.List;
import java.util.Locale;

/**
 * The HTTP/1.1 wire format and the Host rule (native HttpServerService.cpp:80-220 and Http1.cpp:20-220).
 *
 * <p>Internally a header name or value, a method, a target or a URL is a <em>byte string</em>: a Java String whose
 * chars are the bytes (ISO-8859-1), as native keeps them in {@code std::string}. {@link #bytes} and {@link #text}
 * convert.
 */
public final class H1Wire {
    private H1Wire() {}

    /** The bytes of a byte string. */
    public static byte[] bytes(String s) {
        return s.getBytes(StandardCharsets.ISO_8859_1);
    }

    /** The byte string of {@code b[off, off+len)}. */
    public static String text(byte[] b, int off, int len) {
        return new String(b, off, len, StandardCharsets.ISO_8859_1);
    }

    /** {@code statusReason} (HttpServerService.cpp:84-150). */
    public static String statusReason(long status) {
        return switch ((int) Math.max(Math.min(status, Integer.MAX_VALUE), Integer.MIN_VALUE)) {
            case 100 -> "Continue";
            case 101 -> "Switching Protocols";
            case 102 -> "Processing";
            case 103 -> "Early Hints";
            case 200 -> "OK";
            case 201 -> "Created";
            case 202 -> "Accepted";
            case 203 -> "Non-Authoritative Information";
            case 204 -> "No Content";
            case 205 -> "Reset Content";
            case 206 -> "Partial Content";
            case 207 -> "Multi-Status";
            case 208 -> "Already Reported";
            case 226 -> "IM Used";
            case 300 -> "Multiple Choices";
            case 301 -> "Moved Permanently";
            case 302 -> "Found";
            case 303 -> "See Other";
            case 304 -> "Not Modified";
            case 305 -> "Use Proxy";
            case 307 -> "Temporary Redirect";
            case 308 -> "Permanent Redirect";
            case 400 -> "Bad Request";
            case 401 -> "Unauthorized";
            case 402 -> "Payment Required";
            case 403 -> "Forbidden";
            case 404 -> "Not Found";
            case 405 -> "Method Not Allowed";
            case 406 -> "Not Acceptable";
            case 407 -> "Proxy Authentication Required";
            case 408 -> "Request Timeout";
            case 409 -> "Conflict";
            case 410 -> "Gone";
            case 411 -> "Length Required";
            case 412 -> "Precondition Failed";
            case 413 -> "Payload Too Large";
            case 414 -> "URI Too Long";
            case 415 -> "Unsupported Media Type";
            case 416 -> "Range Not Satisfiable";
            case 417 -> "Expectation Failed";
            case 418 -> "I'm a Teapot";
            case 421 -> "Misdirected Request";
            case 422 -> "Unprocessable Entity";
            case 423 -> "Locked";
            case 424 -> "Failed Dependency";
            case 425 -> "Too Early";
            case 426 -> "Upgrade Required";
            case 428 -> "Precondition Required";
            case 429 -> "Too Many Requests";
            case 431 -> "Request Header Fields Too Large";
            case 451 -> "Unavailable For Legal Reasons";
            case 500 -> "Internal Server Error";
            case 501 -> "Not Implemented";
            case 502 -> "Bad Gateway";
            case 503 -> "Service Unavailable";
            case 504 -> "Gateway Timeout";
            case 505 -> "HTTP Version Not Supported";
            case 506 -> "Variant Also Negotiates";
            case 507 -> "Insufficient Storage";
            case 508 -> "Loop Detected";
            case 509 -> "Bandwidth Limit Exceeded";
            case 510 -> "Not Extended";
            case 511 -> "Network Authentication Required";
            default -> "unknown";
        };
    }

    private static final DateTimeFormatter IMF =
            DateTimeFormatter.ofPattern("EEE, dd MMM yyyy HH:mm:ss 'GMT'", Locale.ROOT);

    /** The current time as an IMF-fixdate ({@code httpDate}, HttpServerService.cpp:68-76). */
    public static String httpDate() {
        return ZonedDateTime.now(ZoneOffset.UTC).format(IMF);
    }

    static boolean iequals(String a, String b) {
        return a.length() == b.length() && a.equalsIgnoreCase(b) && ascii(a);
    }

    private static boolean ascii(String a) {
        for (int i = 0; i < a.length(); i++) {
            if (a.charAt(i) >= 0x80) {
                return false;
            }
        }
        return true;
    }

    static String lowerAscii(String s) {
        StringBuilder b = new StringBuilder(s.length());
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            b.append(c >= 'A' && c <= 'Z' ? (char) (c + 32) : c);
        }
        return b.toString();
    }

    static String trim(String s) {
        int a = 0, b = s.length();
        while (a < b && (s.charAt(a) == ' ' || s.charAt(a) == '\t')) {
            a++;
        }
        while (b > a && (s.charAt(b - 1) == ' ' || s.charAt(b - 1) == '\t')) {
            b--;
        }
        return s.substring(a, b);
    }

    private static boolean hasBadChar(String s) {
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (c == '\r' || c == '\n' || c == 0) {
                return true;
            }
        }
        return false;
    }

    /** {@code serializeH1} (HttpServerService.cpp:152-190). */
    public static byte[] serialize(HttpModel.ResponseData r, boolean isHead, boolean keepAlive) {
        long status = (r.status < 200 || r.status > 999) ? 500 : r.status;
        boolean noBody = status == 204 || status == 304;
        StringBuilder sb = new StringBuilder(256);
        sb.append("HTTP/1.1 ").append(status).append(' ').append(statusReason(status)).append("\r\n");
        boolean hasDate = false;
        for (HttpModel.Header h : r.headers) {
            if (h.name().isEmpty() || hasBadChar(h.name()) || hasBadChar(h.value())) {
                continue;
            }
            if (iequals(h.name(), "content-length") || iequals(h.name(), "connection")
                    || iequals(h.name(), "transfer-encoding")) {
                continue;
            }
            if (iequals(h.name(), "date")) {
                hasDate = true;
            }
            sb.append(h.name()).append(": ").append(h.value()).append("\r\n");
        }
        if (!hasDate) {
            sb.append("Date: ").append(httpDate()).append("\r\n");
        }
        if (!noBody) {
            sb.append("Content-Length: ").append(r.body.length).append("\r\n");
        }
        sb.append(keepAlive ? "Connection: keep-alive\r\n\r\n" : "Connection: close\r\n\r\n");
        byte[] head = bytes(sb.toString());
        if (noBody || isHead || r.body.length == 0) {
            return head;
        }
        ByteArrayOutputStream o = new ByteArrayOutputStream(head.length + r.body.length);
        o.writeBytes(head);
        o.writeBytes(r.body);
        return o.toByteArray();
    }

    /** {@code headersAskClose} (HttpServerService.cpp:192-212). */
    public static boolean headersAskClose(List<HttpModel.Header> headers) {
        for (HttpModel.Header h : headers) {
            if (!iequals(h.name(), "connection")) {
                continue;
            }
            for (String part : h.value().split(",", -1)) {
                if (iequals(trim(part), "close")) {
                    return true;
                }
            }
        }
        return false;
    }

    // --- Host (Http1.cpp:60-205) ------------------------------------------------------------------

    private static boolean isHex(char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    }

    private static boolean isAlnum(char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    }

    private static boolean isDigit(char c) {
        return c >= '0' && c <= '9';
    }

    private static boolean isRegNameChar(char c) {
        return isAlnum(c) || "-._~!$&'()*+,;=".indexOf(c) >= 0;
    }

    private static boolean isUnreserved(char c) {
        return isAlnum(c) || "-._~".indexOf(c) >= 0;
    }

    private static boolean validIpv4(String s) {
        int i = 0;
        for (int part = 0; part < 4; part++) {
            if (part > 0) {
                if (i >= s.length() || s.charAt(i) != '.') {
                    return false;
                }
                i++;
            }
            int b = i;
            int v = 0;
            while (i < s.length() && i - b < 3 && isDigit(s.charAt(i))) {
                v = v * 10 + (s.charAt(i++) - '0');
            }
            if (i == b || v > 255 || (i - b > 1 && s.charAt(b) == '0')) {
                return false;
            }
        }
        return i == s.length();
    }

    /** Pieces of a ':'-separated run; -1 when malformed. */
    private static int ipv6Pieces(String part, boolean v4Last) {
        if (part.isEmpty()) {
            return 0;
        }
        int count = 0;
        int b = 0;
        while (true) {
            int e = part.indexOf(':', b);
            String g = e < 0 ? part.substring(b) : part.substring(b, e);
            if (e < 0 && v4Last && g.indexOf('.') >= 0) {
                return validIpv4(g) ? count + 2 : -1;
            }
            if (g.isEmpty() || g.length() > 4) {
                return -1;
            }
            for (int k = 0; k < g.length(); k++) {
                if (!isHex(g.charAt(k))) {
                    return -1;
                }
            }
            count++;
            if (e < 0) {
                return count;
            }
            b = e + 1;
        }
    }

    private static boolean validIpv6(String s) {
        int gap = s.indexOf("::");
        if (gap < 0) {
            return ipv6Pieces(s, true) == 8;
        }
        if (s.indexOf("::", gap + 1) >= 0) {
            return false;
        }
        int n = ipv6Pieces(s.substring(0, gap), false);
        int m = ipv6Pieces(s.substring(gap + 2), true);
        return n >= 0 && m >= 0 && n + m <= 7;
    }

    private static boolean validIpLiteral(String s) {
        if (s.isEmpty()) {
            return false;
        }
        if (s.charAt(0) == 'v' || s.charAt(0) == 'V') {
            int dot = s.indexOf('.');
            if (dot < 0 || dot < 2 || dot + 1 == s.length()) {
                return false;
            }
            for (int k = 1; k < dot; k++) {
                if (!isHex(s.charAt(k))) {
                    return false;
                }
            }
            for (int k = dot + 1; k < s.length(); k++) {
                if (!(isRegNameChar(s.charAt(k)) || s.charAt(k) == ':')) {
                    return false;
                }
            }
            return true;
        }
        int pct = s.indexOf('%');
        if (pct < 0) {
            return validIpv6(s);
        }
        if (!s.startsWith("%25", pct) || pct + 3 == s.length()) {
            return false;
        }
        for (int k = pct + 3; k < s.length();) {
            char c = s.charAt(k);
            if (c == '%') {
                if (k + 2 >= s.length() || !isHex(s.charAt(k + 1)) || !isHex(s.charAt(k + 2))) {
                    return false;
                }
                k += 3;
            } else if (isUnreserved(c)) {
                k++;
            } else {
                return false;
            }
        }
        return validIpv6(s.substring(0, pct));
    }

    /** {@code validHostValue} (Http1.cpp:160-205): {@code uri-host [ ":" port ]}, at most five port digits. */
    public static boolean validHost(String h) {
        if (h.isEmpty()) {
            return false;
        }
        int i = 0;
        if (h.charAt(0) == '[') {
            int close = h.indexOf(']');
            if (close < 0 || !validIpLiteral(h.substring(1, close))) {
                return false;
            }
            i = close + 1;
        } else {
            int n = 0;
            while (i < h.length() && h.charAt(i) != ':') {
                char c = h.charAt(i);
                if (c == '%') {
                    if (i + 2 >= h.length() || !isHex(h.charAt(i + 1)) || !isHex(h.charAt(i + 2))) {
                        return false;
                    }
                    i += 3;
                    n++;
                    continue;
                }
                if (!isRegNameChar(c)) {
                    return false;
                }
                i++;
                n++;
            }
            if (n == 0) {
                return false;
            }
        }
        if (i == h.length()) {
            return true;
        }
        if (h.charAt(i) != ':') {
            return false;
        }
        i++;
        if (h.length() - i > 5) {
            return false;
        }
        for (; i < h.length(); i++) {
            if (!isDigit(h.charAt(i))) {
                return false;
            }
        }
        return true;
    }

    /** {@code authorityOf} (HttpServer.cpp:61-66): an empty host is localhost, an IPv6 literal bracketed. */
    public static String authorityOf(String host, long port) {
        String h = host.isEmpty() ? "localhost" : host;
        if (h.indexOf(':') >= 0 && h.charAt(0) != '[') {
            h = "[" + h + "]";
        }
        return h + ":" + port;
    }
}
