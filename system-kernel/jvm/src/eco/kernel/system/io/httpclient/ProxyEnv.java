package eco.kernel.system.io.httpclient;

import java.util.Locale;
import java.util.function.UnaryOperator;

/**
 * The proxy libcurl 7.88 picks from the environment when no proxy option is set, as both native HTTP
 * clients leave it ({@code detect_proxy} and {@code check_noproxy}, lib/url.c and lib/noproxy.c):
 *
 * <ul>
 *   <li>a host matched by {@code no_proxy} (else {@code NO_PROXY}) goes direct;
 *   <li>otherwise {@code <scheme>_proxy} in lower case; for any scheme but http also the upper-case
 *       {@code <SCHEME>_PROXY} (an upper-case {@code HTTP_PROXY} is never read: CGI's httpoxy); then
 *       {@code all_proxy}, then {@code ALL_PROXY};
 *   <li>the first of those that is set wins, and an empty value means no proxy.
 * </ul>
 *
 * The proxy URL's scheme defaults to http and its port to 1080 ({@code CURL_DEFAULT_PROXY_PORT}).
 * Only HTTP proxies are spoken: a proxy URL with another scheme ({@code socks5://}, {@code https://})
 * makes the transfer fail with {@link CurlCode#COULDNT_CONNECT} (documented divergence).
 */
public final class ProxyEnv {
    private ProxyEnv() {}

    /** The environment lookup; {@code System.getenv} except in self-tests. */
    private static volatile UnaryOperator<String> env = java.lang.System::getenv;

    /** Replaces the environment lookup (self-tests); null restores the process environment. */
    public static void setEnvForTests(UnaryOperator<String> lookup) {
        env = lookup == null ? java.lang.System::getenv : lookup;
    }

    /** One environment variable, or null. */
    public static String getenv(String name) {
        return env.apply(name);
    }

    /** A proxy to go through. */
    public record Proxy(String scheme, String host, int port, String user, String password) {
        /** The proxy's host to connect to (IPv6 brackets removed). */
        public String connectHost() {
            return host.startsWith("[") ? host.substring(1, host.length() - 1) : host;
        }
    }

    /** The proxy for {@code url}, or null to go direct. A malformed proxy URL is {@link CurlUrl.Rejected}. */
    public static Proxy forUrl(CurlUrl url) throws CurlUrl.Rejected {
        String noProxy = getenv("no_proxy");
        if (noProxy == null) {
            noProxy = getenv("NO_PROXY");
        }
        if (checkNoProxy(url.host, noProxy)) {
            return null;
        }
        String name = url.scheme.toLowerCase(Locale.ROOT) + "_proxy";
        String prox = getenv(name);
        if (prox == null && !name.equals("http_proxy")) {
            prox = getenv(name.toUpperCase(Locale.ROOT));
        }
        if (prox == null) {
            prox = getenv("all_proxy");
            if (prox == null) {
                prox = getenv("ALL_PROXY");
            }
        }
        if (prox == null || prox.isEmpty()) {
            return null;
        }
        return parseProxy(prox);
    }

    /** {@code parse_proxy}: the scheme defaults to http and the port to 1080. */
    static Proxy parseProxy(String prox) throws CurlUrl.Rejected {
        String text = CurlUrl.schemeLength(prox, false) > 0 && prox.contains("://") ? prox : "http://" + prox;
        CurlUrl u;
        try {
            u = CurlUrl.parse(text, false, false, false);
        } catch (CurlUrl.Rejected e) {
            throw new CurlUrl.Rejected(CurlCode.COULDNT_RESOLVE_PROXY, "Unsupported proxy syntax in '" + prox + "'");
        }
        int port = u.givenPort >= 0 ? u.givenPort : (u.scheme.equals("https") ? 443 : 1080);
        return new Proxy(u.scheme, u.host, port, u.user == null ? null : unescape(u.user),
                u.password == null ? null : unescape(u.password));
    }

    private static String unescape(String s) {
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (c == '%' && i + 2 < s.length() && Character.digit(s.charAt(i + 1), 16) >= 0
                    && Character.digit(s.charAt(i + 2), 16) >= 0) {
                sb.append((char) Integer.parseInt(s.substring(i + 1, i + 3), 16));
                i += 2;
            } else {
                sb.append(c);
            }
        }
        return sb.toString();
    }

    /**
     * {@code check_noproxy} (lib/noproxy.c, 7.88): "*" alone matches every host; otherwise the list is
     * split at commas and blanks, and an entry matches a host name equal to it or ending in "." plus it
     * (a leading '.' of the entry ignored), case-insensitively; for an IP address the entry must be the
     * same text, or a CIDR block containing it.
     */
    static boolean checkNoProxy(String host, String noProxy) {
        if (noProxy == null || noProxy.isEmpty()) {
            return false;
        }
        if (noProxy.equals("*")) {
            return true;
        }
        String name = host;
        boolean ipv6 = false;
        if (name.startsWith("[")) {
            name = name.substring(1, name.endsWith("]") ? name.length() - 1 : name.length());
            ipv6 = true;
        }
        boolean ipv4 = !ipv6 && CurlUrl.ipv4Normalize(name) != null && name.equals(CurlUrl.ipv4Normalize(name));
        if (!ipv4 && !ipv6 && name.endsWith(".")) {
            name = name.substring(0, name.length() - 1);
        }
        int p = 0;
        int n = noProxy.length();
        while (p < n) {
            while (p < n && (noProxy.charAt(p) == ' ' || noProxy.charAt(p) == '\t')) {
                p++;
            }
            int start = p;
            while (p < n && noProxy.charAt(p) != ' ' && noProxy.charAt(p) != '\t' && noProxy.charAt(p) != ',') {
                p++;
            }
            String token = noProxy.substring(start, p);
            if (!token.isEmpty()) {
                if (ipv4 || ipv6) {
                    int slash = token.indexOf('/');
                    if (slash < 0) {
                        if (token.equalsIgnoreCase(name)) {
                            return true;
                        }
                    } else if (cidrMatch(name, token.substring(0, slash), token.substring(slash + 1))) {
                        return true;
                    }
                } else {
                    String t = token.startsWith(".") ? token.substring(1) : token;
                    if (t.length() == name.length()) {
                        if (t.equalsIgnoreCase(name)) {
                            return true;
                        }
                    } else if (t.length() < name.length() && !t.isEmpty()) {
                        int off = name.length() - t.length();
                        if (name.charAt(off - 1) == '.' && name.regionMatches(true, off, t, 0, t.length())) {
                            return true;
                        }
                    }
                }
            }
            while (p < n && (noProxy.charAt(p) == ',' || noProxy.charAt(p) == ' ' || noProxy.charAt(p) == '\t')) {
                p++;
            }
        }
        return false;
    }

    private static boolean cidrMatch(String ip, String net, String bitsText) {
        try {
            byte[] a = java.net.InetAddress.ofLiteral(ip).getAddress();
            byte[] b = java.net.InetAddress.ofLiteral(net).getAddress();
            if (a.length != b.length) {
                return false;
            }
            int bits = Integer.parseInt(bitsText);
            if (bits < 0 || bits > a.length * 8) {
                return false;
            }
            for (int i = 0; i < bits; i++) {
                int mask = 0x80 >> (i % 8);
                if ((a[i / 8] & mask) != (b[i / 8] & mask)) {
                    return false;
                }
            }
            return true;
        } catch (IllegalArgumentException e) {
            return false;
        }
    }
}
