module Socket.Unix exposing
    ( connect, ListenOptions, defaultListenOptions, listen, peerCredentials )

{-| Programs on the same machine can connect to each other through a name in the file system
instead of a network address, and this module makes such connections and listeners.

A _Unix domain socket_ is a stream socket whose address is a path. A listener creates a _socket
file_ at the path, and a client connects by naming that path. The
[`Connection`](Socket#Connection) and [`Listener`](Socket#Listener) made here are the same types
as for TCP, and are used through [`Socket`](Socket); what is particular to this module is
making them and reading a connection's peer credentials.

The address is the text that [`Path.toPosixString`](Path#toPosixString) prints for the path. On
Linux it must be at most 107 bytes of UTF-8. On native Windows, connecting and listening fail with
[`Socket.NotSupported`](Socket#ErrorKind).

Since the address is a path, most problems with the path are reported as a file operation would
report them: with [`Socket.AddressPathFailed`](Socket#ErrorKind) and the
[`FileSystem.ErrorKind`](FileSystem#ErrorKind) the path would have there, such as
`NoSuchFileOrDirectory`, `NotADirectory`, `LinkLoop`, `ReadOnlyFileSystem`, `PathTooLong` (a
path over the length limit) or `PermissionDenied`. The failures that describe the socket rather
than the path keep their own kinds, for example [`Socket.AddressInUse`](Socket#ErrorKind) when
something already exists at the path to listen on, and
[`Socket.ConnectionRefused`](Socket#ErrorKind) when nobody listens at the path to connect to.

The socket file's path is the only name a connection has. On the side that connected it is the
remote endpoint, and on the side that accepted it is the local endpoint, in both cases as the path
[`Path.toPosixString`](Path#toPosixString) prints, parsed again; the other endpoint is the empty
path, [`Path.empty`](Path#empty).

A Unix domain connection can also tell who is at the other end: its _peer credentials_ are the
process id, user id and group id of the program on the other side.
[`peerCredentials`](#peerCredentials) reads them on the backends that can.


## Connecting

@docs connect


## Listening

@docs ListenOptions, defaultListenOptions, listen


## Peer credentials

@docs peerCredentials

-}

import Eco.Kernel.Socket
import Socket
import Socket.Internal as Internal
import Path exposing (Path)
import Task exposing (Task)


{-| Connects to the listener whose socket file is at `path`.

Fails with:

  - [`Socket.AddressPathFailed`](Socket#ErrorKind) `FileSystem.NoSuchFileOrDirectory` when
    nothing exists at the path, and `AddressPathFailed` with another
    [`FileSystem.ErrorKind`](FileSystem#ErrorKind) for most other problems with the path, such as
    `PermissionDenied` without write permission on the socket file, `NotADirectory` when a part
    of the path is not a directory, or `PathTooLong`;
  - [`Socket.ConnectionRefused`](Socket#ErrorKind) when a file exists at the path but nobody
    listens on it;
  - on Linux, [`Socket.ListenQueueFull`](Socket#ErrorKind) when the operating system's queue of
    connections waiting on that listener is full.

The connection's remote endpoint is `path`, printed and parsed again, and its local endpoint is
the empty path.

-}
connect : Path -> Task Socket.Error Socket.Connection
connect path =
    kUnixConnect (Path.toPosixString path)
        |> Task.map Internal.toConnection
        |> Task.mapError (Internal.toError >> Internal.onUnixPath)


{-| The options for [`listen`](#listen): where to create the socket file, whether a socket file
already there may be replaced, and the mode to give it.

`removeExisting` removes a socket file already at `path` before listening, whether or not a
program still listens on it. Any other kind of file there, a symbolic link included, still makes
`listen` fail with [`Socket.AddressInUse`](Socket#ErrorKind).

`permissions` is the socket file's mode as a number (octal `600` is `384`). Only the low twelve
bits (octal `7777`) are used, and on the JVM backend only the low nine, the read, write and execute
permissions. On the native backend the mode is set before the socket starts listening, so no
client connects before it applies. On the JavaScript and JVM backends it is set just after
listening has started, before the task succeeds, so a client may connect before it applies.
`Nothing`, or a negative number, leaves the mode the process's umask gives. If the mode cannot be
set, `listen` fails.

-}
type alias ListenOptions =
    { path : Path
    , removeExisting : Bool
    , permissions : Maybe Int
    }


{-| Returns the options for listening at `path` with which `listen` fails when anything already
exists there, and which leave the socket file's mode to the umask.
-}
defaultListenOptions : Path -> ListenOptions
defaultListenOptions path =
    { path = path
    , removeExisting = False
    , permissions = Nothing
    }


{-| Starts listening at `options.path`, creating the socket file there.

Fails with:

  - [`Socket.AddressInUse`](Socket#ErrorKind) when something already exists at the path and
    `removeExisting` does not allow it to be removed;
  - [`Socket.AddressPathFailed`](Socket#ErrorKind) for most problems with the path, with the
    [`FileSystem.ErrorKind`](FileSystem#ErrorKind) it would have there: for example
    `NoSuchFileOrDirectory` when a parent directory does not exist, `NotADirectory` when a part
    of the path is not a directory, `PermissionDenied` without write permission on the
    directory, `ReadOnlyFileSystem`, or `PathTooLong`.

A `listen` that fails after creating the socket file removes it again, and so does
[`Socket.closeListener`](Socket#closeListener).

Each connection the listener hands out has as its local endpoint the path printed and parsed
again, and the empty path as its remote endpoint.

-}
listen : ListenOptions -> Task Socket.Error Socket.Listener
listen options =
    let
        mode =
            case options.permissions of
                Just m ->
                    if m < 0 then
                        -1

                    else
                        m

                Nothing ->
                    -1
    in
    kUnixListen (Path.toPosixString options.path) ( options.removeExisting, mode )
        |> Task.map Internal.toListener
        |> Task.mapError (Internal.toError >> Internal.onUnixPath)


{-| Returns the peer credentials of a Unix domain connection: the process id, user id and group
id of the program at the other end, read when the connection was made.

On the JVM backend `pid` is 0 unless the backend can tell that the other end is this same program,
since Java does not report the peer's process id. On native macOS it is 0 when the system does not
give it.

Fails with [`Socket.InvalidInput`](Socket#ErrorKind) for a connection that is not a Unix domain
connection. One that has closed may fail in the same way. Otherwise it fails with
[`Socket.NotSupported`](Socket#ErrorKind) where the credentials cannot be read, as on the
JavaScript backend, which cannot read them for any connection.

-}
peerCredentials : Socket.Connection -> Task Socket.Error { pid : Int, uid : Int, gid : Int }
peerCredentials (Internal.Connection c) =
    kPeerCredentials c.id
        |> Task.map (\( pid, uid, gid ) -> { pid = pid, uid = uid, gid = gid })
        |> Task.mapError Internal.toError



-- KERNELS
-- The annotations fix the kernel ABI: the kernels rely on exactly these argument and result
-- shapes. A failure is an FErr, `( code, message )`. ConnT and ListenT are the tuples
-- `Socket.Internal` decodes.


{-| Asks the kernel to connect to the socket file at the given POSIX path, succeeding with a
ConnT.
-}
kUnixConnect : String -> Task ( String, String ) ( Int, ( Int, Int ), ( ( Int, String, Int ), ( Int, String, Int ) ) )
kUnixConnect =
    Eco.Kernel.Socket.unixConnect


{-| Asks the kernel to listen at the given POSIX path, given `( removeExisting, mode )` with a
mode of -1 for none, succeeding with a ListenT.
-}
kUnixListen : String -> ( Bool, Int ) -> Task ( String, String ) ( Int, ( Int, String, Int ) )
kUnixListen =
    Eco.Kernel.Socket.unixListen


{-| Asks the kernel for the `( pid, uid, gid )` of the peer of the connection with the given id.
-}
kPeerCredentials : Int -> Task ( String, String ) ( Int, Int, Int )
kPeerCredentials =
    Eco.Kernel.Socket.peerCredentials
