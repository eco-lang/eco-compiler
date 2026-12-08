# Elm inside a C++ program, through ports

Three Elm programs, each built as a shared library and run by a small C++ program that talks to it
through its ports. Values cross as Elm values, typed by the program's own types: the host reads
what the program sends through a cursor, in place, and builds what it sends in with a builder.
There is no JSON in between.

| program | Elm | C++ | what it shows |
|---|---|---|---|
| `upcase` | `src/Upcase.elm` | `host.cpp` | whole-`Bytes` ports: emits from a reader thread and from inside a callback, Bytes read in place |
| `orders` | `src/Orders.elm` | `orders.cpp` | a record read through a cursor, answered from inside the callback with a custom type built straight into the Elm heap |
| `vault` | `src/Vault.elm` | `vault.cpp` | `Bytes` nested in records: filled by a worker thread, kept past the callback with `retain()` |

## Build and run

Linux, with `eco` and a C++20 compiler on the `PATH`:

    make
    ./upcase < README.md
    ./upcase < README.md > /dev/null      # just the summary, on stderr
    ./orders
    echo hello > notes.txt && ./vault     # writes notes.txt.sealed

`make` runs two commands per program, which can be run by hand, for example:

    eco make src/Upcase.elm --output=build/libupcase.so
    c++ -std=c++20 -I<eco>/include host.cpp -Lbuild -l:libupcase.so -lm \
        -Wl,-rpath,'$ORIGIN/build' -o upcase

`<eco>` is the directory above the `bin/` that holds `eco`; the headers are in its `include/eco/`.

## How it fits together

Each Elm program runs on its own thread, the *eco thread*, which `eco::start` creates. Only that
thread touches the Elm heap. Each host:

1. **Resolves each port once**, by name, into a handle (`eco::Port input{"input"}`). Nothing is
   looked up by name after that, and a handle may be made before the program starts.
2. **Subscribes** to the outgoing ports. A subscriber runs on the eco thread while the program
   waits, and is given an `eco::Value`, a cursor that reads the Elm value where it lies, valid until
   the subscriber returns. No garbage collection runs meanwhile, so nothing it reads moves, unless
   the subscriber builds with a direct builder (see `orders`).
3. **Starts the program**, then answers it, from the subscribers or from threads of its own.
4. **Waits for the end**, then stops the program and joins it. Once `eco::join` returns, every
   subscriber call has returned too.

## upcase

`host.cpp` feeds standard input to `Upcase.elm` and writes what comes back, upper cased.

| port | direction | what it shows |
|---|---|---|
| `input` | C++ → Elm, `Bytes` | **asynchronous:** a reader thread emits each chunk as it is read |
| `upcase` → `upcased` | Elm → C++ → Elm, `Bytes` | **synchronous:** the host answers from inside the call, writing straight into the Elm heap |
| `output` | Elm → C++, `Bytes` | zero copy: the host writes the Elm value's own bytes to stdout |
| `inputEnded` | C++ → Elm, `Int` | a plain value, made with an `eco::Builder` for the port's type and sent |
| `summary` | Elm → C++, record | read field by field through the cursor, with cached `eco::Field` keys |

Each `input.emit(capacity, fill)` on the reader thread calls `fill` to read into a buffer, which
the eco thread copies into the Elm heap once. Returning `std::nullopt` from `fill` sends nothing,
which is how the end of the input is handled. An emit made inside a subscriber instead writes into
a new Bytes value in the Elm heap itself, so the `upcase` chunk is read in place and the answer
written in place: the round trip copies nothing.

Everything sent in is queued and delivered in order, after whatever the program is doing has
finished. So `inputEnded` reaches the program after the last chunk, but can overtake answers to
`upcase` that the program has not yet asked for; `Upcase.elm` counts what is still out for that
reason.

## orders

`Orders.elm` sends each order out as a record, `{ id, customer, lines : List Line, coupon : Maybe
String }`, and expects a `Verdict` back for each:

```elm
type Verdict
    = Accepted { orderId : Int, total : Float }
    | Rejected Int Reason
    | Held Int (List String)
```

`orders.cpp` answers each order from inside its callback, in two steps:

1. **Read.** `decide` reads the order in place (`order[kLines].elements()`, `order[kCoupon].maybe()`)
   and copies what it needs into a plain C++ `Decision`.
2. **Build.** `eco::Builder::direct(orderVerdict)` makes a *direct builder*, which writes the
   `Verdict` straight into the Elm heap: nothing is copied, neither into a snapshot nor at delivery.
   `writeVerdict` fills it from the `Decision` alone, checking every part against the port's type
   as it goes, and `orderVerdict.send` sends it.

The order matters. Any call to a direct builder may run a garbage collection, which moves Elm
values, so after the first one the `order` cursor is stale: a read through it throws
`eco::StaleValue`. Reading everything first avoids that; a part of the payload to be put into the
answer as it is would be kept with an `eco::Pin` before building. A direct builder works only in the
callback that made it, and is sent only to its own port.

A builder never throws: a part that does not fit makes the send fail with the reason in
`SendResult::message`. `writeVerdict` takes an `eco::Builder&` and uses no payload cursor, so the
same function fills a snapshot builder, `eco::Builder{orderVerdict}`, which works on any thread and
which the eco thread copies into the heap once when it delivers the verdict.

## vault

`Vault.elm` asks the host to read `notes.txt`, has it sealed, and asks the host to write the
result. Bytes go out and in three ways:

- **Nested in an incoming record, from a worker thread.** On `readFile`, a thread of the host's own
  builds `{ path, contents : Bytes }`: `putBytesFill` lets `fread` write the file straight into the
  value being built, and `fileRead.send` sends it.
- **Whole, inside the callback.** On `seal`, the subscriber reads the Bytes in place and
  `sealed.emit` writes the sealed bytes straight into a new Bytes value in the Elm heap.
- **Nested in an outgoing record, kept past the callback.** On `writeFile`, the subscriber
  `retain()`s the record, an `eco::Owned` copy that any thread may read, and hands it to a thread
  that writes the file after the callback has returned.

[docs/embedding.md](https://github.com/eco-lang/eco-compiler/blob/main/docs/embedding.md) has the full rules,
and `<eco/eco_embed.h>` documents every function and result code.
