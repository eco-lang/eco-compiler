//===- SocketUtil.hpp - Small POSIX socket helpers shared by eco/system ---===//
//
// Creating sockets and converting their addresses differ between platforms in small ways, and this component handles
// those differences in one place. It makes and accepts sockets, sets their flags, converts addresses to and from text,
// and names resolver errors. The functions touch no Elm heap and keep no state, so any thread may call them.
//
// Three facts shape the helpers.
//
//   * A descriptor must not leak into a child process, so the sockets made here are close-on-exec. `socketCloexec`
//     sets the flag in the creating call where SOCK_CLOEXEC and SOCK_NONBLOCK are defined, and `acceptCloexec` does
//     so on Linux only. Otherwise it is set just after, and a child started in between inherits the descriptor. On
//     that path `acceptCloexec` can also return a descriptor without the flag.
//   * Writing to a socket whose peer has gone can raise SIGPIPE, which by default ends the process. This
//     component offers two ways to prevent it, each only where the platform supports it. `kSendFlags` covers the
//     send it is passed to. SO_NOSIGPIPE covers the whole socket. It is set on the sockets made here, but a failure
//     to set it is ignored.
//   * The system takes and returns addresses in a binary form. This component converts IP and Unix addresses between
//     that form and text, with a separate port for IP. The text of an IPv6 address may end in a scope, which says
//     which network interface a link-local address belongs to. It follows a '%' and is an interface name or its
//     number, as in "fe80::1%eth0" or "fe80::1%2".
//
// Error convention: functions returning `int` return 0 or an errno value, except `socketCloexec` and `acceptCloexec`,
// which return a descriptor or -1, and `SockAddr::family`. Functions returning `bool` report failure as false and then
// leave their outputs untouched.
//
// On Windows nothing here works with sockets. `socketCloexec` and `acceptCloexec` return -1 with ENOTSUP, and the
// functions that return an errno value return ENOTSUP, except `setNoSigPipe`, which returns 0. The `bool` functions
// return false, `SockAddr::family` and `unixPathMax` return 0, `gaiCode` returns "EAI_FAIL", and `scopeName` gives
// the decimal id, or "" for 0.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_SYSTEM_CORE_SOCKET_UTIL_HPP
#define ECO_SYSTEM_CORE_SOCKET_UTIL_HPP

#include <cstdint>
#include <string>

#ifndef _WIN32
#include <sys/socket.h>
#include <sys/types.h>
#else
struct sockaddr;
typedef int socklen_t;   // the same typedef as ws2tcpip.h
#endif

namespace Eco::System {

/// Returns the symbolic name of an errno value, such as "ECONNREFUSED", as the declaration in Core.hpp describes. The
/// string is static and must not be freed. The function is declared again here so that socket code need not include the
/// heap headers that Core.hpp brings in.
const char* errnoName(int err);

/// The flags to pass to `send`, `sendto` and `sendmsg` so that a write to a socket whose peer has gone fails without
/// raising SIGPIPE: MSG_NOSIGNAL where the platform defines it. Otherwise it is 0, which prevents nothing.
#if !defined(_WIN32) && defined(MSG_NOSIGNAL)
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

// --- sockets and their flags ------------------------------------------------

/// Sets FD_CLOEXEC on `fd`. Returns 0, or the errno from fcntl.
int setCloexec(int fd);
/// Sets O_NONBLOCK on `fd`. Returns 0, or the errno from fcntl. The flag belongs to the open file description, so it
/// applies to every duplicate of `fd` too.
int setNonBlocking(int fd);
/// Stops writes to the socket `fd` from raising SIGPIPE, by setting SO_NOSIGPIPE, where the platform defines that
/// option. Returns 0, or the errno from setsockopt. Elsewhere it does nothing and returns 0.
int setNoSigPipe(int fd);

/// Creates a socket as socket(2) does, close-on-exec, non-blocking when `nonBlocking` is set, and with SO_NOSIGPIPE
/// where that exists. Returns the descriptor, which the caller must close.
///
/// On failure it returns -1 with the error in errno, and also in `*err` unless `err` is null. On success `*err` is not
/// written. If close-on-exec or non-blocking cannot be set, the socket is closed and the call fails. A failure to set
/// SO_NOSIGPIPE is ignored.
int socketCloexec(int domain, int type, int protocol, bool nonBlocking, int* err);

/// Accepts a connection on `listenFd` as accept(2) does, close-on-exec, non-blocking when `nonBlocking` is set, and
/// with SO_NOSIGPIPE where that exists. Returns the descriptor, which the caller must close. `addr` and `len` are
/// passed to accept and may both be null. A call that fails may still have written to them. When `nonBlocking` is
/// false, O_NONBLOCK is left as accept or accept4 set it.
///
/// On failure it returns -1 with the error in errno, and also in `*err` unless `err` is null. On success `*err` is not
/// written. EINTR is returned, not retried. A failure to set SO_NOSIGPIPE is ignored.
///
/// On Linux accept4 itself sets the flags. Elsewhere they are set after accept: a failure to set close-on-exec is
/// ignored, so the returned descriptor may lack it, while a failure to set O_NONBLOCK closes the descriptor and fails
/// the call.
int acceptCloexec(int listenFd, bool nonBlocking, struct sockaddr* addr, socklen_t* len,
                  int* err);

// --- addresses ----------------------------------------------------------------

/// A socket address of any family, together with its length.
///
/// A `len` of 0 means that there is no address. Code that has the system fill in `ss` must set `len` as well; nothing
/// checks that the two agree.
struct SockAddr {
#ifndef _WIN32
    struct sockaddr_storage ss;
#else
    alignas(8) unsigned char ss[128];
#endif
    socklen_t len = 0;

    /// Makes an empty address, with `ss` zeroed.
    SockAddr();
    /// Returns a pointer to `ss`, valid while this SockAddr lives.
    struct sockaddr* get() { return reinterpret_cast<struct sockaddr*>(&ss); }
    /// Returns a pointer to `ss`, valid while this SockAddr lives.
    const struct sockaddr* get() const { return reinterpret_cast<const struct sockaddr*>(&ss); }
    /// Returns the family of the stored address, or AF_UNSPEC when `len` is 0.
    int family() const;
};

/// Writes to `out` the AF_INET or AF_INET6 address for `text` and `port`. `text` is IPv4 in dotted decimal, or any IPv6
/// text that inet_pton accepts, optionally followed by '%' and a scope that `parseScope` accepts.
///
/// Returns 0, or EINVAL, leaving `out` untouched, for a port outside 0 to 65535, a NUL in `text`, text that is
/// neither kind of address, a scope on an IPv4 address, or a scope that `parseScope` rejects. Host names are not
/// looked up.
int inetToSockaddr(const std::string& text, int64_t port, SockAddr& out);

/// Converts an AF_INET or AF_INET6 address to text and port. A non-zero IPv6 scope id is appended as '%' and its
/// `scopeName`.
///
/// Returns false, leaving the outputs untouched, when `sa` is null or of another family, or when `len` is shorter than
/// that family's address structure. The family is read whatever `len` is, so a non-null `sa` must have one to read.
bool sockaddrToInet(const struct sockaddr* sa, socklen_t len, std::string& text, int64_t& port);
/// Converts `sa` as the overload that takes a pointer does. An empty `sa` gives false.
inline bool sockaddrToInet(const SockAddr& sa, std::string& text, int64_t& port) {
    return sockaddrToInet(sa.get(), sa.len, text, port);
}

/// Returns the text for an IPv6 scope id: the name of the interface with that number, the number in decimal if no name
/// is found, or "" for 0.
std::string scopeName(uint32_t scopeId);
/// Parses `scope`, the text after the '%', into a scope id. Text made only of digits is the number itself, which is not
/// checked against the interfaces that exist. Anything else is looked up as an interface name, read up to its first
/// NUL.
///
/// Returns false, leaving `scopeId` untouched, when `scope` is empty or longer than 15 characters, when a number has
/// more than 10 digits or does not fit in 32 bits, or when no interface is found for the name.
bool parseScope(const std::string& scope, uint32_t& scopeId);

/// Writes to `out` the AF_UNIX address for `path`, with a length that covers the path and a terminating NUL.
///
/// Returns 0, or an errno value, leaving `out` untouched: ENAMETOOLONG when `path` has `unixPathMax()` bytes or more,
/// ENOENT when it is empty, and EINVAL when it contains a NUL, checked in that order. So it cannot make an unnamed
/// address, which has no path, or an abstract one, which is a Linux name that starts with a NUL and is not a file.
int unixSockaddr(const std::string& path, SockAddr& out);
/// Returns the size in bytes of the path field of an AF_UNIX address on this platform, or 0 on Windows, where
/// `unixSockaddr` accepts no path. Elsewhere the longest path it accepts is one byte shorter, to leave room for
/// the NUL.
size_t unixPathMax();
/// Converts an AF_UNIX address to its path, which ends at the first NUL, at `len`, or at the end of the path field,
/// whichever comes first. An address with no path, and an abstract one, whose first path byte is NUL, both give "".
///
/// Returns false, leaving `path` untouched, when `sa` is null or of another family. The family is read whatever `len`
/// is, so a non-null `sa` must have one to read.
bool sockaddrToUnixPath(const struct sockaddr* sa, socklen_t len, std::string& path);

/// Rewrites an AF_INET address in place as the IPv4-mapped AF_INET6 address ::ffff:a.b.c.d with the same port, the form
/// in which an IPv6 socket takes an IPv4 address. Returns whether it did so; any other `sa` is left unchanged.
bool mapIPv4ToIPv6(SockAddr& sa);

// --- name lookup --------------------------------------------------------------

/// Returns the error code for the getaddrinfo failure `gaiErr`: "ENOTFOUND" for EAI_NONAME and EAI_NODATA, "EAI_AGAIN"
/// for EAI_AGAIN, "ENOMEM" for EAI_MEMORY, `errnoName(sysErrno)` for EAI_SYSTEM, and "EAI_FAIL" for anything else.
///
/// `sysErrno` is used only for EAI_SYSTEM and should be errno as it was right after getaddrinfo returned. The string is
/// static and must not be freed.
const char* gaiCode(int gaiErr, int sysErrno);

} // namespace Eco::System

#endif // ECO_SYSTEM_CORE_SOCKET_UTIL_HPP
