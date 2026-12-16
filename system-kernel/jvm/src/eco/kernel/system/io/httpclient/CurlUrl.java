package eco.kernel.system.io.httpclient;

/**
 * A URL as libcurl 7.88's URL API parses and prints it (lib/urlapi.c), for the HTTP clients that port
 * libcurl-based native code. The native clients hand libcurl the Elm URL string; libcurl parses it with
 * {@code CURLU_GUESS_SCHEME | CURLU_NON_SUPPORT_SCHEME} and replaces it by the normalised form
 * ({@code parseurlandfillconn}, lib/url.c), which is what {@code CURLINFO_EFFECTIVE_URL} reports, and a
 * redirect's {@code Location} is resolved against the current URL with
 * {@code CURLU_URLENCODE | CURLU_ALLOW_SPACE} ({@code Curl_follow}, lib/transfer.c). This class
 * reproduces that: the reject rules (control characters, spaces, bad hosts and ports), the scheme
 * guess, the IPv4 normalisation, the dot-segment removal, the relative-reference rules of
 * {@code concat_url} and the URL-encoding of a redirect target.
 *
 * <p>Every string is a byte string ({@link ByteText}): one char per byte of the native string, which
 * libcurl treats as opaque bytes (they pass through, and a redirect target escapes them).
 */
public final class CurlUrl {
    /** A URL libcurl refuses ({@code CURLUcode} mapped to a {@code CURLcode} by {@code Curl_uc_to_curlcode}). */
    public static final class Rejected extends Exception {
        private static final long serialVersionUID = 1L;
        /** The CURLcode the transfer ends with. */
        public final CurlCode code;

        Rejected(CurlCode code, String message) {
            super(message, null, false, false);
            this.code = code;
        }
    }

    /** The scheme, lower-cased. */
    public final String scheme;
    /** The user name and password of the authority, or null. */
    public final String user;
    public final String password;
    /** The host as written (an IPv6 literal keeps its brackets; an IPv4 shorthand is normalised). */
    public final String host;
    /** The port number given in the URL, or -1. */
    public final int givenPort;
    /** The path, beginning with '/', dot segments removed. */
    public final String path;
    /** The query without its '?', or null. */
    public final String query;
    /** The fragment without its '#', or null (never sent). */
    public final String fragment;

    private CurlUrl(String scheme, String user, String password, String host, int givenPort, String path,
            String query, String fragment) {
        this.scheme = scheme;
        this.user = user;
        this.password = password;
        this.host = host;
        this.givenPort = givenPort;
        this.path = path;
        this.query = query;
        this.fragment = fragment;
    }

    /** The default port of {@code scheme}, or -1 for a scheme this client does not speak. */
    public static int defaultPort(String scheme) {
        return switch (scheme) {
            case "http" -> 80;
            case "https" -> 443;
            default -> -1;
        };
    }

    /** The port the transfer connects to. */
    public int port() {
        return givenPort >= 0 ? givenPort : defaultPort(scheme);
    }

    /** The host to connect to: an IPv6 literal without its brackets. */
    public String connectHost() {
        return host.startsWith("[") ? host.substring(1, host.length() - 1) : host;
    }

    /** Whether the host is an IP literal (no SNI is sent for one, as libcurl). */
    public boolean hostIsIpLiteral() {
        return host.startsWith("[") || isDottedQuad(host);
    }

    /**
     * The {@code Host} header value: the host and, when it differs from the scheme's default, the port
     * ({@code Curl_http_host}, lib/http.c).
     */
    public String hostHeader() {
        int p = port();
        return p == defaultPort(scheme) ? host : host + ":" + p;
    }

    /** The origin-form request target: the path and the query. */
    public String requestTarget() {
        return query == null ? path : path + "?" + query;
    }

    /** The absolute-form target sent to an HTTP proxy: no credentials, no default port, no fragment. */
    public String proxyTarget() {
        return scheme + "://" + hostHeader() + requestTarget();
    }

    /**
     * The URL as {@code curl_url_get(CURLUPART_URL)} prints it (the effective URL): an empty query is
     * left out here, though the request line keeps its '?' ({@link #requestTarget}).
     */
    @Override
    public String toString() {
        StringBuilder sb = new StringBuilder(scheme).append("://");
        if (user != null) {
            sb.append(user);
            if (password != null) {
                sb.append(':').append(password);
            }
            sb.append('@');
        }
        sb.append(host);
        if (givenPort >= 0) {
            sb.append(':').append(givenPort);
        }
        sb.append(path);
        if (query != null && !query.isEmpty()) {
            sb.append('?').append(query);
        }
        if (fragment != null) {
            sb.append('#').append(fragment);
        }
        return sb.toString();
    }

    // ---------------------------------------------------------------------------------------------
    // Parsing (parseurl, urlapi.c)
    // ---------------------------------------------------------------------------------------------

    /**
     * Parses {@code url} as the easy interface's first URL: {@code CURLU_GUESS_SCHEME}, spaces refused.
     */
    public static CurlUrl parse(String url) throws Rejected {
        return parse(url, true, false, false);
    }

    /**
     * {@code parseurl}: {@code guess} is CURLU_GUESS_SCHEME, {@code allowSpace} CURLU_ALLOW_SPACE,
     * {@code encode} CURLU_URLENCODE.
     */
    static CurlUrl parse(String url, boolean guess, boolean allowSpace, boolean encode) throws Rejected {
        // junkscan: control characters, and a space unless allowed.
        for (int i = 0; i < url.length(); i++) {
            char c = url.charAt(i);
            if (c < 0x20 || c == 0x7F || (c == ' ' && !allowSpace)) {
                throw malformed("Malformed input to a URL function");
            }
        }
        if (url.isEmpty()) {
            throw malformed("Malformed input to a URL function");
        }
        int schemeLen = schemeLength(url, guess);
        String scheme;
        String rest;
        if (schemeLen > 0) {
            scheme = url.substring(0, schemeLen).toLowerCase(java.util.Locale.ROOT);
            int p = schemeLen + 1;
            int slashes = 0;
            while (p < url.length() && url.charAt(p) == '/' && slashes < 4) {
                p++;
                slashes++;
            }
            if (slashes < 1 || slashes > 3) {
                throw malformed("Bad slashes in URL");
            }
            rest = url.substring(p);
        } else {
            if (!guess) {
                throw malformed("Malformed input to a URL function");
            }
            rest = url;
            scheme = null;
        }
        int hostEnd = indexOfAny(rest, "/?#", 0);
        String authority = hostEnd < 0 ? rest : rest.substring(0, hostEnd);
        String tail = hostEnd < 0 ? "" : rest.substring(hostEnd);

        String user = null;
        String password = null;
        int at = authority.indexOf('@');
        if (at >= 0) {
            String login = authority.substring(0, at);
            authority = authority.substring(at + 1);
            int colon = login.indexOf(':');
            if (colon >= 0) {
                user = login.substring(0, colon);
                password = login.substring(colon + 1);
            } else {
                user = login;
            }
        }
        // Curl_parse_port
        int givenPort = -1;
        String host = authority;
        int portAt;
        if (authority.startsWith("[")) {
            int close = authority.indexOf(']');
            portAt = close < 0 ? -1 : authority.indexOf(':', close);
        } else {
            portAt = authority.lastIndexOf(':');
        }
        if (portAt >= 0) {
            host = authority.substring(0, portAt);
            String ps = authority.substring(portAt + 1);
            if (ps.isEmpty()) {
                if (scheme == null) {
                    throw malformed("Port number was not a decimal number between 0 and 65535");
                }
            } else {
                if (!isDigit(ps.charAt(0))) {
                    throw malformed("Port number was not a decimal number between 0 and 65535");
                }
                long v = 0;
                int i = 0;
                while (i < ps.length() && isDigit(ps.charAt(i))) {
                    v = Math.min(v * 10 + (ps.charAt(i) - '0'), 1L << 40);
                    i++;
                }
                if (v > 0xFFFF || i != ps.length()) {
                    throw malformed("Port number was not a decimal number between 0 and 65535");
                }
                givenPort = (int) v;
            }
        }
        if (host.isEmpty()) {
            if (scheme == null || !"file".equals(scheme)) {
                throw malformed("No host part in the URL");
            }
        } else if (host.startsWith("[")) {
            if (!validIpv6(host)) {
                throw malformed("Bad IPv6 address");
            }
        } else {
            host = percentDecodeHost(host);
            for (int i = 0; i < host.length(); i++) {
                if (" \r\n\t/:#?!@{}[]\\$'\"^`*<>=;,+&()%".indexOf(host.charAt(i)) >= 0) {
                    throw malformed("Bad hostname");
                }
            }
            String v4 = ipv4Normalize(host);
            if (v4 != null) {
                host = v4;
            }
        }
        if (scheme == null) {
            scheme = guessScheme(host);
        }

        // path, query, fragment
        String fragment = null;
        int hash = tail.indexOf('#');
        if (hash >= 0) {
            if (hash + 1 < tail.length()) {
                fragment = tail.substring(hash + 1);
            }
            tail = tail.substring(0, hash);
        }
        String query = null;
        int q = tail.indexOf('?');
        if (q >= 0) {
            query = tail.substring(q + 1);
            tail = tail.substring(0, q);
        }
        String path = tail;
        if (encode) {
            path = urlEncode(path, true);
            if (query != null) {
                query = urlEncode(query, false);
            }
        }
        if (path.isEmpty()) {
            path = "/";
        } else {
            path = removeDotSegments(path);
            if (!path.startsWith("/")) {
                path = "/" + path;
            }
        }
        return new CurlUrl(scheme, user, password, host, givenPort, path, query, fragment);
    }

    /**
     * Resolves a redirect's {@code Location} value against this URL ({@code Curl_follow}: curl_url_set
     * with CURLU_URLENCODE | CURLU_ALLOW_SPACE, and {@code concat_url} for a relative reference).
     */
    public CurlUrl resolve(String location) throws Rejected {
        if (schemeLength(location, false) > 0) {
            return parse(location, false, true, true);
        }
        return parse(concat(toString(), location), false, true, true);
    }

    /** {@code concat_url} (urlapi.c, libcurl 7.88). */
    private static String concat(String base, String rel) {
        StringBuilder url = new StringBuilder(base);
        int protsepAt = base.indexOf("//");
        int protsep = protsepAt < 0 ? 0 : protsepAt + 2;
        boolean hostChanged = false;
        String use = rel;
        boolean protsepNull = false;
        if (!rel.startsWith("/")) {
            int level = 0;
            int qm = url.indexOf("?", protsep);
            if (qm >= 0) {
                url.setLength(qm);
            }
            if (!use.startsWith("?")) {
                int slash = url.lastIndexOf("/");
                if (slash >= protsep) {
                    url.setLength(slash);
                }
            }
            int sl = url.indexOf("/", protsep);
            if (sl >= 0) {
                protsep = sl + 1;
            } else {
                protsepNull = true;
            }
            if (use.startsWith("./")) {
                use = use.substring(2);
            }
            while (use.startsWith("../")) {
                level++;
                use = use.substring(3);
            }
            if (!protsepNull) {
                while (level-- > 0) {
                    int slash = url.lastIndexOf("/");
                    if (slash >= protsep) {
                        url.setLength(slash);
                    } else {
                        url.setLength(protsep);
                        break;
                    }
                }
            }
        } else {
            if (rel.startsWith("//")) {
                url.setLength(protsep);
                use = rel.substring(2);
                hostChanged = true;
            } else {
                int slash = url.indexOf("/", protsep);
                if (slash >= 0) {
                    int qm = url.indexOf("?", protsep);
                    if (qm >= 0 && qm < slash) {
                        slash = qm;
                    }
                    url.setLength(slash);
                } else {
                    int qm = url.indexOf("?", protsep);
                    if (qm >= 0) {
                        url.setLength(qm);
                    }
                }
            }
        }
        boolean protsepEmpty = !protsepNull && url.length() == protsep;
        if (!(use.startsWith("/") || protsepEmpty || use.startsWith("?"))) {
            url.append('/');
        }
        url.append(urlEncodeRelative(use, !hostChanged));
        return url.toString();
    }

    /** {@code urlencode_str} for a reference appended by {@code concat_url}. */
    private static String urlEncodeRelative(String s, boolean relative) {
        int hostSep = 0;
        if (!relative) {
            int sep = indexOfAny(s, "/?", 0);
            hostSep = sep < 0 ? s.length() : sep;
        }
        StringBuilder sb = new StringBuilder();
        boolean left = true;
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (i < hostSep) {
                sb.append(c);
                continue;
            }
            if (c == ' ') {
                sb.append(left ? "%20" : "+");
                continue;
            }
            if (c == '?') {
                left = false;
            }
            appendEscaped(sb, c);
        }
        return sb.toString();
    }

    /** {@code urlencode_str} for the path ({@code path} true) or the query of a parsed URL. */
    private static String urlEncode(String s, boolean path) {
        StringBuilder sb = new StringBuilder();
        boolean left = path;
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (c == ' ') {
                sb.append(left ? "%20" : "+");
                continue;
            }
            if (c == '?') {
                left = false;
            }
            appendEscaped(sb, c);
        }
        return sb.toString();
    }

    /** A byte above 0x7F ({@code urlchar_needs_escaping}) as "%xx", lower-case hex (byte strings, {@link ByteText}). */
    private static void appendEscaped(StringBuilder sb, char c) {
        if (c < 0x80 || c > 0xFF) {
            sb.append(c);
            return;
        }
        sb.append('%').append(Character.forDigit((c >> 4) & 0xF, 16)).append(Character.forDigit(c & 0xF, 16));
    }

    /**
     * {@code Curl_is_absolute_url}: the length of a leading scheme ({@code ALPHA *(ALNUM / "+" / "-" /
     * ".")} then ':'), or 0; with {@code guess}, the ':' must be followed by '/'.
     */
    static int schemeLength(String url, boolean guess) {
        int i = 0;
        if (url.isEmpty() || !isAlpha(url.charAt(0))) {
            return 0;
        }
        for (i = 1; i < url.length() && i < 40; i++) {
            char c = url.charAt(i);
            if (!(isAlpha(c) || isDigit(c) || c == '+' || c == '-' || c == '.')) {
                break;
            }
        }
        if (i < url.length() && url.charAt(i) == ':'
                && (!guess || (i + 1 < url.length() && url.charAt(i + 1) == '/'))) {
            return i;
        }
        return 0;
    }

    /** The scheme libcurl guesses from a host name (urlapi.c guess_scheme). */
    private static String guessScheme(String host) {
        String h = host.toLowerCase(java.util.Locale.ROOT);
        for (String p : new String[] {"ftp", "dict", "ldap", "imap", "smtp", "pop3"}) {
            if (h.startsWith(p + ".")) {
                return p;
            }
        }
        return "http";
    }

    /**
     * {@code ipv4_normalize}: one to four parts, each decimal, octal (leading 0) or hex (0x); the last
     * part fills the remaining bytes. Returns the dotted quad, or null when {@code h} is not such an
     * address.
     */
    static String ipv4Normalize(String h) {
        String[] parts = h.split("\\.", -1);
        if (parts.length < 1 || parts.length > 4) {
            return null;
        }
        long[] v = new long[parts.length];
        for (int i = 0; i < parts.length; i++) {
            String p = parts[i];
            if (p.isEmpty()) {
                return null;
            }
            int radix = 10;
            String digits = p;
            if (p.length() > 1 && p.charAt(0) == '0' && (p.charAt(1) == 'x' || p.charAt(1) == 'X')) {
                radix = 16;
                digits = p.substring(2);
                if (digits.isEmpty()) {
                    return null;
                }
            } else if (p.length() > 1 && p.charAt(0) == '0') {
                radix = 8;
                digits = p.substring(1);
            }
            long n = 0;
            for (int k = 0; k < digits.length(); k++) {
                int d = Character.digit(digits.charAt(k), radix);
                if (d < 0) {
                    return null;
                }
                n = n * radix + d;
                if (n > 0xFFFFFFFFL) {
                    return null;
                }
            }
            v[i] = n;
        }
        long addr;
        switch (v.length) {
            case 1 -> addr = v[0];
            case 2 -> {
                if (v[0] > 0xFF || v[1] > 0xFFFFFF) {
                    return null;
                }
                addr = (v[0] << 24) | v[1];
            }
            case 3 -> {
                if (v[0] > 0xFF || v[1] > 0xFF || v[2] > 0xFFFF) {
                    return null;
                }
                addr = (v[0] << 24) | (v[1] << 16) | v[2];
            }
            default -> {
                for (long x : v) {
                    if (x > 0xFF) {
                        return null;
                    }
                }
                addr = (v[0] << 24) | (v[1] << 16) | (v[2] << 8) | v[3];
            }
        }
        if (addr > 0xFFFFFFFFL) {
            return null;
        }
        return ((addr >> 24) & 0xFF) + "." + ((addr >> 16) & 0xFF) + "." + ((addr >> 8) & 0xFF) + "." + (addr & 0xFF);
    }

    /**
     * The host name with its %XX escapes decoded, as libcurl 7.88 decodes it before checking it
     * ({@code Curl_urldecode} with REJECT_CTRL): a '%' not followed by two hex digits stays (and is then
     * refused as a bad host character); a decoded control character is refused the same way, by being
     * kept as the '%' sequence.
     */
    private static String percentDecodeHost(String h) {
        if (h.indexOf('%') < 0) {
            return h;
        }
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < h.length(); i++) {
            char c = h.charAt(i);
            if (c == '%' && i + 2 < h.length() && Character.digit(h.charAt(i + 1), 16) >= 0
                    && Character.digit(h.charAt(i + 2), 16) >= 0) {
                int v = Integer.parseInt(h.substring(i + 1, i + 3), 16);
                if (v < 0x20 || v == 0x7F) {
                    sb.append('%');
                    continue;
                }
                sb.append((char) v);
                i += 2;
            } else {
                sb.append(c);
            }
        }
        return sb.toString();
    }

    private static boolean isDottedQuad(String h) {
        String[] p = h.split("\\.", -1);
        if (p.length != 4) {
            return false;
        }
        for (String s : p) {
            if (s.isEmpty() || s.length() > 3) {
                return false;
            }
            for (int i = 0; i < s.length(); i++) {
                if (!isDigit(s.charAt(i))) {
                    return false;
                }
            }
        }
        return true;
    }

    /** A bracketed IPv6 literal: hex digits, ':' and '.', an optional zone ("%25..."). */
    private static boolean validIpv6(String h) {
        if (!h.endsWith("]") || h.length() < 4) {
            return false;
        }
        String in = h.substring(1, h.length() - 1);
        int zone = in.indexOf('%');
        String addr = zone < 0 ? in : in.substring(0, zone);
        for (int i = 0; i < addr.length(); i++) {
            char c = addr.charAt(i);
            if (!(Character.digit(c, 16) >= 0 || c == ':' || c == '.')) {
                return false;
            }
        }
        try {
            java.net.InetAddress a = java.net.InetAddress.ofLiteral(addr);
            return a instanceof java.net.Inet6Address;
        } catch (IllegalArgumentException e) {
            return false;
        }
    }

    /** RFC 3986 section 5.2.4 (libcurl's {@code dedotdotify}). */
    static String removeDotSegments(String in) {
        StringBuilder out = new StringBuilder();
        String s = in;
        while (!s.isEmpty()) {
            if (s.startsWith("../")) {
                s = s.substring(3);
            } else if (s.startsWith("./")) {
                s = s.substring(2);
            } else if (s.startsWith("/./")) {
                s = s.substring(2);
            } else if (s.equals("/.")) {
                s = "/";
            } else if (s.startsWith("/../")) {
                s = s.substring(3);
                trimLastSegment(out);
            } else if (s.equals("/..")) {
                s = "/";
                trimLastSegment(out);
            } else if (s.equals(".") || s.equals("..")) {
                s = "";
            } else {
                int next = s.indexOf('/', s.startsWith("/") ? 1 : 0);
                if (next < 0) {
                    next = s.length();
                }
                out.append(s, 0, next);
                s = s.substring(next);
            }
        }
        return out.toString();
    }

    private static void trimLastSegment(StringBuilder out) {
        int slash = out.lastIndexOf("/");
        out.setLength(Math.max(slash, 0));
    }

    private static int indexOfAny(String s, String chars, int from) {
        for (int i = from; i < s.length(); i++) {
            if (chars.indexOf(s.charAt(i)) >= 0) {
                return i;
            }
        }
        return -1;
    }

    private static boolean isAlpha(char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    }

    private static boolean isDigit(char c) {
        return c >= '0' && c <= '9';
    }

    private static Rejected malformed(String why) {
        return new Rejected(CurlCode.URL_MALFORMAT, "URL rejected: " + why);
    }
}
