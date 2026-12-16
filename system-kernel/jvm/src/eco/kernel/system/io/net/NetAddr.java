package eco.kernel.system.io.net;

import eco.kernel.system.io.Errno;
import java.net.Inet4Address;
import java.net.Inet6Address;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.NetworkInterface;
import java.net.SocketAddress;
import java.net.SocketException;
import java.net.UnknownHostException;
import java.nio.charset.StandardCharsets;

/**
 * Address text in and out, as the native socket kernels read and print it (system-kernel/src/eco-system/Core/
 * SocketUtil.cpp): {@code inet_pton}-strict parsing with an optional IPv6 scope ({@link #parse}), {@code inet_ntop}
 * printing with the scope's interface name ({@link #format}), and the Unix path rules of {@code unixSockaddr}.
 * No name is ever resolved here. Pure; any thread.
 */
public final class NetAddr {
    private NetAddr() {}

    /** {@code sizeof(sockaddr_un::sun_path)} on Linux. */
    public static final int UNIX_PATH_MAX = 108;

    /** A parsed IP address with the family of the socket it needs (native {@code SockAddr}). */
    public record Inet(InetAddress address, int port, boolean v6) {
        /** The socket address to connect, bind or send to. */
        public InetSocketAddress socketAddress() {
            return new InetSocketAddress(address, port);
        }
    }

    /**
     * {@code inetToSockaddr} (SocketUtil.cpp): IPv4 dotted decimal, or IPv6 text with an optional {@code %scope}
     * (all digits an index, else an interface name). Returns null for EINVAL: a port outside 0..65535, a NUL, text
     * neither family accepts, a scope on IPv4, or a bad scope.
     */
    public static Inet parse(String text, long port) {
        if (port < 0 || port > 65535 || text.indexOf('\0') >= 0) {
            return null;
        }
        String addr = text;
        String scope = null;
        int pct = text.indexOf('%');
        if (pct >= 0) {
            addr = text.substring(0, pct);
            scope = text.substring(pct + 1);
        }
        try {
            if (scope == null) {
                byte[] v4 = parseIPv4(addr);
                if (v4 != null) {
                    return new Inet(InetAddress.getByAddress(v4), (int) port, false);
                }
            }
            byte[] v6 = parseIPv6(addr);
            if (v6 == null) {
                return null;
            }
            int scopeId = 0;
            if (scope != null) {
                long s = parseScope(scope);
                if (s < 0) {
                    return null;
                }
                scopeId = (int) s;
            }
            // Inet6Address keeps an IPv4-mapped address as IPv6 only through getByAddress with a scope.
            return new Inet(Inet6Address.getByAddress(null, v6, scopeId), (int) port, true);
        } catch (UnknownHostException e) {
            return null;
        }
    }

    /** {@code parseScope}: a decimal index or an interface name; -1 when rejected. */
    static long parseScope(String scope) {
        if (scope.isEmpty() || scope.length() > 15) {
            return -1;
        }
        boolean digits = true;
        for (int i = 0; i < scope.length(); i++) {
            char c = scope.charAt(i);
            if (c < '0' || c > '9') {
                digits = false;
                break;
            }
        }
        if (digits) {
            if (scope.length() > 10) {
                return -1;
            }
            long v = Long.parseLong(scope);
            return v > 0xFFFFFFFFL ? -1 : v;
        }
        try {
            NetworkInterface ni = NetworkInterface.getByName(scope);
            return ni == null || ni.getIndex() <= 0 ? -1 : ni.getIndex();
        } catch (SocketException e) {
            return -1;
        }
    }

    /** glibc {@code inet_pton4}: four decimal octets, no leading zeros, nothing else. */
    public static byte[] parseIPv4(String s) {
        byte[] out = new byte[4];
        int octets = 0;
        int i = 0;
        int n = s.length();
        if (n == 0) {
            return null;
        }
        while (i < n) {
            if (octets == 4) {
                return null;
            }
            int start = i;
            int v = 0;
            while (i < n && s.charAt(i) >= '0' && s.charAt(i) <= '9') {
                if (i > start && s.charAt(start) == '0') {
                    return null;
                }
                v = v * 10 + (s.charAt(i) - '0');
                if (v > 255) {
                    return null;
                }
                i++;
            }
            if (i == start) {
                return null;
            }
            out[octets++] = (byte) v;
            if (i < n) {
                if (s.charAt(i) != '.' || octets == 4) {
                    return null;
                }
                i++;
                if (i == n) {
                    return null;
                }
            }
        }
        return octets == 4 ? out : null;
    }

    /** glibc {@code inet_pton6}: hex groups, one {@code ::}, an optional dotted IPv4 tail. */
    public static byte[] parseIPv6(String s) {
        byte[] out = new byte[16];
        int n = s.length();
        int i = 0;
        int tp = 0;
        int colonp = -1;
        if (n == 0) {
            return null;
        }
        if (s.charAt(0) == ':') {
            if (n < 2 || s.charAt(1) != ':') {
                return null;
            }
            i = 1;
        }
        int curtok = i;
        boolean sawXdigit = false;
        int val = 0;
        int digits = 0;
        while (i < n) {
            char ch = s.charAt(i++);
            int d = Character.digit(ch, 16);
            if (d >= 0 && ch < 128) {
                if (digits >= 4) {
                    return null;
                }
                val = (val << 4) | d;
                digits++;
                sawXdigit = true;
                continue;
            }
            if (ch == ':') {
                curtok = i;
                if (!sawXdigit) {
                    if (colonp >= 0) {
                        return null;
                    }
                    colonp = tp;
                    continue;
                } else if (i == n) {
                    return null;
                }
                if (tp + 2 > 16) {
                    return null;
                }
                out[tp++] = (byte) (val >> 8);
                out[tp++] = (byte) val;
                sawXdigit = false;
                digits = 0;
                val = 0;
                continue;
            }
            if (ch == '.' && tp + 4 <= 16) {
                byte[] v4 = parseIPv4(s.substring(curtok));
                if (v4 == null) {
                    return null;
                }
                java.lang.System.arraycopy(v4, 0, out, tp, 4);
                tp += 4;
                sawXdigit = false;
                break;
            }
            return null;
        }
        if (sawXdigit) {
            if (tp + 2 > 16) {
                return null;
            }
            out[tp++] = (byte) (val >> 8);
            out[tp++] = (byte) val;
        }
        if (colonp >= 0) {
            if (tp == 16) {
                return null;
            }
            int moved = tp - colonp;
            for (int k = 1; k <= moved; k++) {
                out[16 - k] = out[colonp + moved - k];
                out[colonp + moved - k] = 0;
            }
            tp = 16;
        }
        return tp == 16 ? out : null;
    }

    /**
     * {@code sockaddrToInet}'s text of {@code a}: {@code inet_ntop} form, an IPv6 scope as {@code %name}. The JDK
     * reports an IPv4-mapped peer of an IPv6 socket as an IPv4 address; {@code socketV6} prints it back as the
     * kernel gave it, {@code ::ffff:a.b.c.d}.
     */
    public static String format(InetAddress a, boolean socketV6) {
        if (a instanceof Inet4Address) {
            String v4 = a.getHostAddress();
            return socketV6 ? "::ffff:" + v4 : v4;
        }
        Inet6Address a6 = (Inet6Address) a;
        String text = formatV6(a6.getAddress());
        int scope = a6.getScopeId();
        if (scope == 0 && a6.getScopedInterface() != null) {
            scope = a6.getScopedInterface().getIndex();
        }
        if (scope != 0) {
            text += "%" + scopeName(scope);
        }
        return text;
    }

    /** The text and port of a socket address, as {@link #format}; a null address gives the unspecified one. */
    public static String formatHost(SocketAddress sa, boolean socketV6) {
        if (sa instanceof InetSocketAddress isa && isa.getAddress() != null) {
            return format(isa.getAddress(), socketV6);
        }
        return socketV6 ? "::" : "0.0.0.0";
    }

    /** {@code scopeName}: the interface name of an index, or the decimal index. */
    static String scopeName(int scopeId) {
        try {
            NetworkInterface ni = NetworkInterface.getByIndex(scopeId);
            if (ni != null && !ni.getName().isEmpty()) {
                return ni.getName();
            }
        } catch (SocketException e) {
            // fall through to the number
        }
        return Integer.toUnsignedString(scopeId);
    }

    /** glibc {@code inet_ntop6}: the longest run of two or more zero groups as {@code ::}, IPv4 tails dotted. */
    public static String formatV6(byte[] b) {
        int[] w = new int[8];
        for (int i = 0; i < 8; i++) {
            w[i] = ((b[2 * i] & 0xff) << 8) | (b[2 * i + 1] & 0xff);
        }
        int bestBase = -1;
        int bestLen = 0;
        int curBase = -1;
        int curLen = 0;
        for (int i = 0; i < 8; i++) {
            if (w[i] == 0) {
                if (curBase < 0) {
                    curBase = i;
                    curLen = 1;
                } else {
                    curLen++;
                }
            } else if (curBase >= 0) {
                if (bestBase < 0 || curLen > bestLen) {
                    bestBase = curBase;
                    bestLen = curLen;
                }
                curBase = -1;
            }
        }
        if (curBase >= 0 && (bestBase < 0 || curLen > bestLen)) {
            bestBase = curBase;
            bestLen = curLen;
        }
        if (bestBase >= 0 && bestLen < 2) {
            bestBase = -1;
        }
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < 8; i++) {
            if (bestBase >= 0 && i >= bestBase && i < bestBase + bestLen) {
                if (i == bestBase) {
                    sb.append(':');
                }
                continue;
            }
            if (i != 0) {
                sb.append(':');
            }
            if (i == 6 && bestBase == 0 && (bestLen == 6 || (bestLen == 5 && w[5] == 0xffff))) {
                sb.append(b[12] & 0xff).append('.').append(b[13] & 0xff).append('.').append(b[14] & 0xff)
                        .append('.').append(b[15] & 0xff);
                break;
            }
            sb.append(Integer.toHexString(w[i]));
        }
        if (bestBase >= 0 && bestBase + bestLen == 8) {
            sb.append(':');
        }
        return sb.toString();
    }

    /**
     * {@code unixSockaddr}'s checks, in its order: ENAMETOOLONG when the UTF-8 length is at least
     * {@link #UNIX_PATH_MAX}, ENOENT for an empty path, EINVAL for a NUL; 0 when the path can be used.
     */
    public static int checkUnixPath(String path) {
        if (path.getBytes(StandardCharsets.UTF_8).length >= UNIX_PATH_MAX) {
            return Errno.ENAMETOOLONG;
        }
        if (path.isEmpty()) {
            return Errno.ENOENT;
        }
        if (path.indexOf('\0') >= 0) {
            return Errno.EINVAL;
        }
        return 0;
    }
}
