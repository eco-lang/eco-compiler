effect module Terminal where { subscription = MySub } exposing
    ( Configuration, Size, configuration
    , StandardStream(..), isTerminal
    , setStdinRawMode, setTitle
    , onResize
    )

{-| A program run from a terminal may want to colour its output, draw to the
size of the window, read single keypresses or set the window title. This
module tells it whether a terminal is there, how many colours it can show and
how big it is, and lets it switch stdin into raw mode, set the title and hear
about resizes.

A _terminal_ here is a standard stream connected to a terminal device rather
than to a file or a pipe. `configuration` and `setTitle` act on stdout, and
`setStdinRawMode` on stdin: `configuration` gives `Nothing` and the other two
do nothing when that stream is not a terminal. There is therefore no setup
step, and none of the tasks can fail. `isTerminal` tells whether any one of
the three standard streams is a terminal, for instance to decide whether to
colour what a program writes to stderr.

On the native backend on Windows, running `configuration`, `setStdinRawMode` or
`setTitle`, or subscribing with `onResize`, stops the program with a fatal error
saying it is not supported there yet. `isTerminal` works there.

On the JVM backend, the size of the window and raw mode depend on the external
program `stty`. Without it the size cannot be read and raw mode is not switched
on.


## Configuration

@docs Configuration, Size, configuration


## Standard streams

@docs StandardStream, isTerminal


## Commands

@docs setStdinRawMode, setTitle


## Subscriptions

@docs onResize

-}

import Eco.Kernel.Terminal
import Platform
import Process
import Task exposing (Task)


{-| What is known about the terminal on stdout: how many colours it can show,
and the size of its window in character cells.

`colorDepth` is a number of bits per colour: `1` for no colour, `4` for 16
colours, `8` for 256 colours and `24` for true colour. It is not asked of the
terminal but guessed from the environment, by the first of these rules that
applies:

  - a non-empty `NO_COLOR`, or `TERM=dumb`, gives `1`;
  - `FORCE_COLOR` set to exactly `0`, `1`, `2` or `3` gives `1`, `4`, `8` or
    `24`;
  - `COLORTERM` set to `truecolor` or `24bit` gives `24`;
  - a `TERM` ending in `256color` gives `8`;
  - otherwise it is `4`.

The size is the one stdout reports or, when it reports none or a width of zero,
the one another standard stream that is a terminal reports (stdin, then
stderr, on the native and JVM backends; stderr on the JS backend). `columns` and
`rows` are both `0` when none can be read.

-}
type alias Configuration =
    { colorDepth : Int
    , columns : Int
    , rows : Int
    }


{-| The size of a terminal window, in character cells.
-}
type alias Size =
    { columns : Int
    , rows : Int
    }


{-| Gets the configuration of the terminal on stdout, or `Nothing` when stdout
is not a terminal, as when the output is redirected to a file or a pipe.

The size is looked up each time the task runs, so a later run can report a
different one.

-}
configuration : Task x (Maybe Configuration)
configuration =
    kGetConfiguration
        |> Task.mapError never
        |> Task.map
            (Maybe.map
                (\( colorDepth, columns, rows ) ->
                    { colorDepth = colorDepth, columns = columns, rows = rows }
                )
            )


{-| One of the process's three standard streams, which `System.Environment`
holds as `stdin`, `stdout` and `stderr`.
-}
type StandardStream
    = Stdin
    | Stdout
    | Stderr


{-| Tells whether a standard stream is a terminal, rather than a file or a pipe.

A program that colours its output can ask this of the stream it writes to: a
program run as `prog 2> errors.log` has a terminal on stdout but not on stderr.

On the JVM backend, a system without `/proc/self/fd`, such as macOS or Windows,
gives one answer for all three streams.

-}
isTerminal : StandardStream -> Task x Bool
isTerminal stream =
    kIsTerminal
        (case stream of
            Stdin ->
                0

            Stdout ->
                1

            Stderr ->
                2
        )
        |> Task.mapError never


{-| Switches stdin into raw mode with `True`, and back to its original mode with
`False`. It does nothing when stdin is not a terminal.

In its original mode a terminal usually hands input over a line at a time,
once the user presses enter. In raw mode every keypress is sent over the stdin
stream as it happens, and is not echoed. Key combinations such as Ctrl-C arrive
as input too, rather than raising a signal, so `System.onSignalInterrupt` does
not see them.

The original mode is the one stdin had just before raw mode was last switched
on, so `False` keeps a change made while raw mode was off.

The terminal is also taken out of raw mode when the process exits, including
when the native runtime stops the program with a fatal error, and when an
interrupt (`SIGINT`) or terminate (`SIGTERM`) signal that the program does not
subscribe to ends it. In a native program embedded in a host application, which
keeps its own signal handling, these signals do not restore it, and on the JS
backend a signal does not once the program has subscribed to it, even if it no
longer does. A process that is aborted in some other way, or ended by another
signal, can leave raw mode on.

Except in such an embedded program, while the program subscribes to one of the
two signals, with `System.onSignalInterrupt` or `System.onSignalTerminate`, that
signal does not end it and raw mode stays on.

-}
setStdinRawMode : Bool -> Task x ()
setStdinRawMode toggle =
    kSetStdInRawMode toggle
        |> Task.mapError never


{-| Sets the title of the terminal window, as shown in the title bar or tab of a
terminal emulator.

It writes the title escape sequence (OSC 2) to stdout when stdout is a
terminal, and does nothing otherwise, so the sequence never ends up in a
redirected file or pipe. ASCII control characters, DEL included, and the C1
control characters U+0080 to U+009F are removed from `title` first, so that
none of them (BEL, ESC or ST in particular) can end the sequence early. Whether
the title changes is up to the terminal, and a failure to write is ignored.

-}
setTitle : String -> Task x ()
setTitle title =
    kSetTitle title
        |> Task.mapError never


{-| Creates a subscription to changes in the size of the terminal, which sends
the size.

On the JS backend the size sent can be the one from before the resize, if the
program had not used the stream it is read from when it subscribed.

A size arrives when the program receives `SIGWINCH`, the signal the operating
system sends when a terminal's window is resized, and may equal the previous
one. It is read as `configuration` reads its size, with the same fallback also
when stdout is not a terminal, and nothing arrives when no size can be read, or,
on the native backend, when the program is embedded in a host application. The
subscription does not keep the program running.

-}
onResize : (Size -> msg) -> Sub msg
onResize toMsg =
    subscription (OnResize (\( columns, rows ) -> toMsg { columns = columns, rows = rows }))



-- EFFECT MANAGER
--
-- These definitions run only on the JS backend. In their place the native
-- backend runs the C++ manager registered as "Terminal"
-- (src/eco-system/Terminal/TerminalManager.{hpp,cpp}), and the JVM backend the
-- Java one (jvm/src/eco/kernel/system/Terminal.java). Both read MySub by its
-- constructor layout: keep the three in sync. On JS,
-- one listener process (a kernel binding that never completes) runs while
-- there is at least one OnResize subscription, and is killed when the last one
-- goes away.


{-| A subscription the manager holds. `OnResize` carries the function that turns
a new size, as `( columns, rows )`, into the program's message.
-}
type MySub msg
    = OnResize (( Int, Int ) -> msg)


{-| Applies `f` to the messages a subscription produces.
-}
subMap : (a -> b) -> MySub a -> MySub b
subMap f (OnResize tagger) =
    OnResize (tagger >> f)


{-| The manager's state on the JS backend: the current subscriptions' message
functions, in the order the program declared them, and the listener process
while there are any.
-}
type alias State msg =
    { taggers : List (( Int, Int ) -> msg)
    , listener : Maybe Process.Id
    }


{-| A message the listener process sends to the manager. `Resized` carries the
new size as `( columns, rows )`.
-}
type Event
    = Resized ( Int, Int )


{-| The manager's starting state: no subscriptions and no listener.
-}
init : Task Never (State msg)
init =
    Task.succeed { taggers = [], listener = Nothing }


{-| Replaces the stored subscriptions with `subs`, starting the listener process
when the first subscription appears and killing it when the last one goes.
-}
onEffects : Platform.Router msg Event -> List (MySub msg) -> State msg -> Task Never (State msg)
onEffects router subs state =
    let
        -- Effects arrive in reverse order of declaration.
        taggers =
            List.reverse subs
                |> List.map (\(OnResize tagger) -> tagger)
    in
    case ( taggers, state.listener ) of
        ( [], Just pid ) ->
            Process.kill pid
                |> Task.map (\_ -> { taggers = [], listener = Nothing })

        ( [], Nothing ) ->
            Task.succeed { taggers = [], listener = Nothing }

        ( _, Just pid ) ->
            Task.succeed { taggers = taggers, listener = Just pid }

        ( _, Nothing ) ->
            Process.spawn (kAttachResizeListener (\size -> Platform.sendToSelf router (Resized size)))
                |> Task.map (\pid -> { taggers = taggers, listener = Just pid })


{-| Sends a new size to every current subscription, in the order they were
declared, leaving the state unchanged.
-}
onSelfMsg : Platform.Router msg Event -> Event -> State msg -> Task Never (State msg)
onSelfMsg router (Resized size) state =
    state.taggers
        |> List.map (\tagger -> Platform.sendToApp router (tagger size))
        |> Task.sequence
        |> Task.map (\_ -> state)



-- KERNELS
-- The type annotations fix the kernel ABI: the kernels rely on exactly these
-- argument and result shapes.


{-| A task that reads the terminal on stdout as `( colorDepth, columns, rows )`,
or `Nothing` when stdout is not a terminal.
-}
kGetConfiguration : Task Never (Maybe ( Int, Int, Int ))
kGetConfiguration =
    Eco.Kernel.Terminal.getConfiguration


{-| Produces a task that tells whether the standard stream with the given file
descriptor (0 stdin, 1 stdout, 2 stderr) is a terminal.
-}
kIsTerminal : Int -> Task Never Bool
kIsTerminal =
    Eco.Kernel.Terminal.isTerminal


{-| Produces a task that switches stdin into raw mode or back to its original
mode.
-}
kSetStdInRawMode : Bool -> Task Never ()
kSetStdInRawMode =
    Eco.Kernel.Terminal.setStdInRawMode


{-| Produces a task that writes the title escape sequence to stdout when it is a
terminal.
-}
kSetTitle : String -> Task Never ()
kSetTitle =
    Eco.Kernel.Terminal.setTitle



-- JS-only kernel, used by the effect manager above; it has no C++ or Java
-- counterpart.


{-| Produces a task that never completes and, until its process is killed, runs
the task the given function makes from the `( columns, rows )` it reads on each
`SIGWINCH` for which a size can be read.
-}
kAttachResizeListener : (( Int, Int ) -> Task Never ()) -> Task Never ()
kAttachResizeListener =
    Eco.Kernel.Terminal.attachResizeListener
