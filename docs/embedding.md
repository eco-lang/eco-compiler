# Embedding a program in a C or C++ host

An Eco program can be built as a library and run inside another application, the *host*. The host
starts the program, and the two talk through the program's Elm ports. Values cross as Elm values,
typed by the program's own types: the host reads an outgoing value in place through a *cursor*,
keeps it past the call as an *owned value*, and makes incoming values and flags with a *builder*,
which can also write an answer straight into the program's heap from inside a callback. There is
no JSON text in between.

This page covers the headers, the model, reading, keeping and building values in C and C++,
direct builders, flags, the fast paths for `Bytes`, the Node addon's conversions, the threading
rules, and how to move a host from the JSON ports of earlier releases.

`examples/cpp-ports` in the distribution has three complete, small programs, each an Elm program
built as a library plus a C++ host:

| program | what it shows |
|---|---|
| `upcase` (`host.cpp`, `src/Upcase.elm`) | whole-`Bytes` ports: an emit from a reader thread, an emit from inside a callback straight into the Elm heap, Bytes read in place; an `Int` sent with a builder and a record read field by field |
| `orders` (`orders.cpp`, `src/Orders.elm`) | a record with a list and a `Maybe` read through a cursor, answered from inside the callback with a custom type built straight into the Elm heap by a direct builder |
| `vault` (`vault.cpp`, `src/Vault.elm`) | `Bytes` nested in records, in and out: filled by a worker thread, kept with `retain()` and written by another |

The examples below are taken from them, from the hosts `test/embed/echo_host.c` and
`test/embed/bytes_host.cpp`, and from `test/support/DirectHarness.hpp`, a C host that builds
directly.

## Building

Give `eco make` an output ending in `.so` (or `.node` for a Node.js addon):

    eco make src/Main.elm --output=build/libmain.so

The headers are installed with Eco, in `include/eco/` next to the `bin/` that holds `eco`
(`/usr/local/include/eco/` for the `.deb`):

| header | for |
|---|---|
| `<eco/eco_embed.h>` | C (C99), and the ABI everything else is built on |
| `<eco/eco_embed.hpp>` | C++20: `eco::Port`, `eco::Value`, `eco::Owned`, `eco::Builder`, RAII subscriptions, spans and lambdas |

    c++ -std=c++20 host.cpp -I<eco>/include build/libmain.so -lm -o host

The library leaves the math library to the host, so link `-lm`.

## The model

The program runs on its own thread, the *eco thread*, which `eco_app_start` creates. Only the eco
thread runs Elm code or touches the Elm heap. Hosts call in from any thread:

- **Outgoing ports** (`port out : T -> Cmd msg`) call the host's subscribers on the eco thread, while
  the program waits at the port. Each call, a *delivery*, gets a cursor that reads the Elm value
  where it lies. A callback should return promptly.
- **Incoming ports** (`port in : (T -> msg) -> Sub msg`) take a value from any host thread. It is
  checked against the port's type, queued, and copied into the heap by the eco thread once the
  current work has finished. Large `Bytes` and Strings can skip the copy: lent memory and large
  bodies in snapshot memory are taken over as they are ("Lending memory", below).
- **No garbage collection runs during a callback,** except inside a call to a direct builder
  (below). A callback that does not build directly can rely on the payload, and every span or
  string segment read through its cursor, staying where it is for the whole call.

A host holds a value in one of three ways:

| form | where the objects are | valid | threads |
|---|---|---|---|
| borrowed cursor (`eco_value`, `eco::Value`) | the live Elm heap | during the delivery that received it | the eco thread, inside that delivery |
| owned value (`eco_owned_value`, `eco::Owned`) | snapshot space, outside the collected heap | until the last reference is dropped | any; immutable |
| snapshot builder (`eco_builder_new`, `eco::Builder{type}`) | snapshot space, being written | until finished, sent or freed | one thread at a time |
| direct builder (`eco_builder_new_direct`, `eco::Builder::direct`) | the live Elm heap, being written | until sent, freed, or its delivery returns | the eco thread, inside that delivery |

A cursor reads borrowed and owned values the same way, because an owned value is a copy in the
heap's own layout. Every read checks the cursor first: one used after its delivery has returned,
or on another thread, is refused (`ECO_VALUE_EXPIRED`, `eco::ExpiredValue`), and one used after a
collection (which only a direct-builder call can cause) is refused too (`ECO_VALUE_STALE`,
`eco::StaleValue`). Neither is ever read through. Owned cursors are never refused.

Every type Elm allows on a port can cross, and on native code also `Bytes` anywhere in a value,
`Char`, `Dict`, `Set`, custom types (opaque package types included) and `Dynamic`. The compiler
refuses, with a `PORT TYPE` error, a payload or flags type that holds a function, a `Task`, a
`Regex` or another value the runtime can neither read nor build.

## Port handles and types

Resolve a port's name once, then use the handle. A handle is valid for the life of the process and
may be made before the program has started:

```c
eco_port* out = eco_port_get("echoOut");
int kind = eco_port_kind(out);    // ECO_PORT_OUT once the program has registered it
eco_type t = eco_port_type(out);  // ECO_TYPE_NONE until then
```

```cpp
const eco::Port submitOrder{"submitOrder"};
const eco::Port orderVerdict{"orderVerdict"};
```

A port registers as the program starts, inside `eco_app_start`. Until then its kind is
`ECO_PORT_UNREGISTERED`, its type `ECO_TYPE_NONE`, and sends to it are refused. Subscribing before
start is fine, and is how a host sees what the program sends from `init`.

A port's type is an id in the program's type graph, and the `eco_type_*` functions describe it:
its kind (`eco_type_kind`: `ECO_INT`, `ECO_RECORD`, `ECO_CUSTOM`, ...), a record's fields in name
order, a custom type's constructors and their arguments, and the printed type
(`eco_type_print`, as `Dynamic.typeName` gives it: `"List Int"`, `{ a : Int }`). `eco_type_lookup`
goes the other way. In an embedded program the graph is known from load time, so `eco_flags_type`
and the type functions work before `eco_app_start`. Type ids belong to one build of the program,
so an owned value means something only in the process that made it.

The library carries its type information in `__eco_program_info`, which has one of two versions.
Version 1 points at a packed type graph, for a program built with the default type table.
Version 2 is `{ 2, root count, roots, flags descriptor }`, for a program built with
`names.typeDescs` on, where each type is a descriptor named by its key. The library tells the two
apart by the first word. For version 2 it registers the descriptors when it is loaded. That
numbers them in key order and gives the same graph and the same `eco_type_*` answers as version 1
for the same program. Nothing a host sees changes: type ids are still dense, still per build and
per process, and a host should name types by `eco_type_print`, never by a remembered id.

## Reading outgoing values

A subscriber gets a cursor at the payload. In C, the read functions return the value, or 0, NULL
or `ECO_TYPE_NONE` on failure with the reason in `eco_last_value_status()` and `eco_last_error()`;
the navigation functions (`eco_value_at`, `eco_value_field`, `eco_value_just`,
`eco_value_dynamic`) return an `ECO_VALUE_*` code. From `test/embed/echo_host.c`:

```c
static void on_echo_out(const eco_value* payload, void* user) {
    printf("HOST echoOut: %lld\n", (long long)eco_value_int(payload));
    /* Bounce it back: kept, then sent, which takes the reference. */
    eco_port_send_value(eco_port_get("echoIn"), eco_value_retain(payload));
}
...
eco_port_subscribe_value(eco_port_get("echoOut"), on_echo_out, NULL, NULL);
```

A record's fields are read by name (`eco_value_field`) or by index in name order
(`eco_value_at`, with `eco_type_field_index`). Lists, arrays, sets, dicts and JSON arrays and
objects are walked with an iterator:

```c
eco_value lines, line;
eco_value_field(order, "lines", &lines);
eco_iter* it = eco_iter_new(&lines);
while (eco_iter_next(it, &line, NULL) == 1) { /* ... */ }   /* 0 at the end, < 0 on an error */
eco_iter_free(it);
```

A String is copied out as UTF-8 with `eco_value_string_utf8`, or read in place, run by run, with
`eco_value_string_segments` (UTF-16, ASCII or UTF-8 runs, never flattened). A Bytes value is read
in place with `eco_value_bytes`.

In C++ an `eco::Value` throws on a programming error: the wrong kind, a missing field or
constructor (`eco::TypeError`), or a cursor that is no longer valid (`eco::ExpiredValue`,
`eco::StaleValue`). A port's
type is fixed when the program is compiled, so these are bugs, not outcomes. From `orders.cpp`:

```cpp
const eco::Field kId{"id"}, kLines{"lines"}, kSku{"sku"}, kQuantity{"quantity"},
    kUnitPrice{"unitPrice"}, kCoupon{"coupon"};

Decision decide(const eco::Value& order) {
    Decision d;
    d.id = order[kId].asInt();
    for (const eco::Value& line : order[kLines].elements()) {
        std::string sku = line[kSku].asString();
        const int64_t quantity = line[kQuantity].asInt();
        // ...
        d.total += static_cast<double>(quantity) * line[kUnitPrice].asFloat();
    }
    if (std::optional<eco::Value> coupon = order[kCoupon].maybe()) { /* ... */ }
    return d;
}
```

An `eco::Field` resolves its name to a slot the first time it is read from a record type and
caches it, so later reads cost one comparison; `value["name"]` works too. Other reads:
`asBool`, `asChar` (a `char32_t`), `asBytes()` (a `std::span`, in place), `forEachSegment`,
`size()`, `operator[](i)` (a tuple element, a constructor argument, an Array element),
`ctorName()`/`ctorIndex()`, `entries()` (a Dict's key/value pairs), `dynamicPayload()`, `kind()`,
`type()`, and `status()`, which never throws.

## Keeping a value

A borrowed cursor and anything read through it are valid only during the call. To keep a value,
retain it: `eco_value_retain` (`Value::retain()`) copies it into snapshot space once, sharing
kept, and returns an owned value. An owned value is refcounted (`eco_value_ref`,
`eco_value_unref`; in C++, copying an `eco::Owned` adds a reference) and immutable, and may be
read and dropped on any thread. A span read from it is valid while the owned value lives. From
`vault.cpp`, where a worker thread writes a file after the callback has returned:

```cpp
eco::Subscription onWrite = writeFile.subscribe([](const eco::Value& file) {
    std::thread([owned = file.retain()]() mutable {
        const eco::Value v = owned.root();
        const std::string path = v["path"].asString();
        std::span<const uint8_t> data = v["contents"].asBytes();   // valid while `owned` lives
        // ... write data to path ...
    }).detach();
});
```

Retaining fails (NULL, or `eco::Error` in C++) only for a value that holds a function, which only a
`Dynamic` can, or when snapshot space is full. An owned value can be sent as it is to an incoming
port of the same type: `eco_port_send_value(in, eco_value_retain(payload))` above forwards a
value with one copy into snapshot space and one into the heap, and no rebuilding.

## Building incoming values

A builder makes one value of a program type from its parts, checking each part against the type it
expects next: a record field's, a constructor argument's, a list element's, a dict key's, a `Just`
payload's. A part that does not fit refuses with a path in the words of Elm's JSON decoder errors
(`Expecting an INT at _.items[3].count`), and the builder is spent: nothing more is written, and
every later call fails with the same code. There are two kinds of builder with the same calls. A
*snapshot builder*, described here, runs on any thread and writes into snapshot memory, so the eco
thread copies the result into the heap once. A *direct builder* writes straight into the heap from
inside a callback; see "Direct builders" below.

In C (the example from the header):

```c
eco_port* in = eco_port_get("onP2PSend");
eco_builder* b = eco_builder_for_port(in);     /* or eco_builder_new(eco_port_type(in)) */
eco_begin_record(b);
eco_field(b, "messageId"); eco_put_int(b, 2);
eco_field(b, "subjectId"); eco_put_int(b, 1);
eco_end(b);
if (eco_port_send_builder(in, b) != 0)         /* consumes the builder in every case */
    fprintf(stderr, "refused: %s\n", eco_last_error());
```

Every builder call returns an `ECO_BUILD_*` code (`ECO_BUILD_OK` is 0). Containers are opened with
`eco_begin_list`, `_array`, `_tuple`, `_record`, `_ctor` (by name or index), `_just`, `_dict` (key,
value, key, value, ...; unsorted, a key given twice keeps its last value), `_set`, `_dynamic`, and
`eco_json_begin_array`/`_object` at a `Json.Value` position, and each is closed by `eco_end`. A
nullary constructor is `eco_put_ctor`, `Nothing` is `eco_put_nothing`. `eco_builder_finish` turns a
builder into an owned value (NULL on error, with `eco_last_build_status()` and `eco_last_error()`);
`eco_port_send_builder` finishes and sends; `eco_builder_free` drops one unsent.

In C++ an `eco::Builder` never throws: building from dynamic data can fail as an ordinary outcome,
so its first error sticks, later calls do nothing, and `finish()` or the send reports it. Structure
is built by functions that build the children, with begin and end paired for you. `orders.cpp`
answers each order with a `Verdict`:

```elm
type Verdict
    = Accepted { orderId : Int, total : Float }
    | Rejected Int Reason
    | Held Int (List String)
```

```cpp
void writeVerdict(const Decision& d, eco::Builder& v) {
    switch (d.kind) {
    case Decision::Kind::Accepted:
        v.ctor("Accepted", [&](eco::Builder& a) {
            a.record([&](eco::Builder& r) { r.field("orderId", d.id).field("total", d.total); });
        });
        break;
    case Decision::Kind::OutOfStock:
        v.ctor("Rejected", [&](eco::Builder& a) {
            a.put(d.id).ctor("OutOfStock", [&](eco::Builder& r) { r.put(d.detail); });
        });
        break;
    // ...
    }
}
```

`writeVerdict` writes from plain C++ data, so it fills either kind of builder. On any thread, a
snapshot builder for the port:

```cpp
eco::Builder verdict{orderVerdict};
writeVerdict(d, verdict);
if (eco::SendResult sent = orderVerdict.send(std::move(verdict)); !sent)
    std::fprintf(stderr, "verdict refused: %s\n", sent.message.c_str());
```

`orders.cpp` itself answers from inside the callback with a direct builder; see "Direct builders"
below.

`put` is one constrained overload set: an integer is an `Int` (an unsigned value above the largest
`Int` is a build error), a floating-point value a `Float`, exactly `bool` a `Bool`, a `std::string_view`
or `const char*` a UTF-8 `String`, a `std::u16string_view` a UTF-16 one. Characters, pointers,
`nullptr` and class types do not compile: say `putChar` for a `Char`. The other methods are
`putUnit`, `putBytes`, `putBytesFill`, `putValue` (a sub-value from a cursor, copied, sharing kept),
`list`, `array`, `tuple`, `set`, `record`/`field`, `ctor`, `just`/`nothing`, `dict`/`entry`,
`dynamic`, and `jsonNull`, `jsonBool`, `jsonInt`, `jsonFloat`, `jsonString`, `jsonArray`,
`jsonObject`/`jsonMember` for `Json.Value` positions. `ok()`, `status()` and `error()` give the
state. A snapshot builder's `putValue` copies the sub-value into the build.

A send returns `eco::SendResult`: `code` is `Queued`, `NotAPort` (not a registered incoming port,
or the program has stopped) or `Rejected` (a value of the wrong type, or a failed builder), with
the reason in `message`; it converts to `true` when queued. The C sends return 0, 1 or 2 for the
same three.

## Direct builders

A callback that answers its payload, such as a request handler or a transform, can build the
answer straight into the program's heap with a *direct builder*. Nothing is copied: no snapshot,
and no copy at delivery. A direct builder has exactly the calls of a snapshot builder, so code that
writes a value into an `eco_builder*` or an `eco::Builder&` fills either. From `orders.cpp`:

```cpp
eco::Subscription onOrder = submitOrder.subscribe([](const eco::Value& order) {
    const Decision d = decide(order);                              // 1. read in place
    eco::Builder verdict = eco::Builder::direct(orderVerdict);    // 2. build straight into the heap
    writeVerdict(d, verdict);
    if (eco::SendResult sent = orderVerdict.send(std::move(verdict)); !sent)
        std::fprintf(stderr, "verdict refused: %s\n", sent.message.c_str());
});
```

In C the builder is `eco_builder_new_direct(port)`, and it is sent with `eco_port_send_builder`.

**Any direct-builder call may collect.** The builder allocates in the heap, and an allocation may
start a garbage collection, which moves objects. After any direct-builder call, then:

- a borrowed cursor made before it is *stale*: a read through it is refused with
  `ECO_VALUE_STALE` (`eco::StaleValue` in C++), never made through a moved object;
- a raw pointer or span read through such a cursor (`eco_value_bytes`, `asBytes()`, a String
  segment) may point at memory that has moved. The runtime cannot catch this, so do not keep one
  across a builder call.

Everything else you can call in a callback still never collects: reads, retains, snapshot
builders, sends, emits. Owned cursors are never stale.

**Read, pin, then build.** So that nothing goes stale under you:

1. Read what you need from the payload into plain C or C++ values (`decide` above copies numbers
   and strings out of the order).
2. *Pin* any part of the payload you will put into the answer: `eco_value_pin(&v, &handle)`, or
   `eco::Pin pin{v}` in C++. A pin keeps the value, wherever it moves, until the delivery returns.
3. Only then build. Put a pinned part with `eco_handle_value(handle, &fresh)` and
   `eco_put_value(b, &fresh)`, or `putValue(pin)` in C++, which reads it fresh at the call.

Two more ways to get a fresh cursor after a collection: `eco_callback_payload(&v)`
(`eco::callbackPayload()`) gives the delivery's payload where it now is, and navigating from it or
from a pin gives fresh cursors at its parts. `eco_value_status(&v)` (`Value::status()`) tells, without
throwing, whether a cursor is still fresh. These calls work only inside a delivery
(`ECO_VALUE_NOT_IN_CALLBACK` elsewhere). A cursor inside a `Json.Value` tree that has no word of
its own cannot be pinned (`ECO_VALUE_NOT_PINNABLE`): pin the `Json.Value` and navigate again. An
owned value needs no pin, and pinning one is refused the same way.

**Sharing and Bytes.** `eco_put_value` into a direct builder shares a fresh borrowed value, the
payload's own objects, with no copy; an owned value is copied into the heap. To transform payload
Bytes into the answer, use `eco_put_bytes_fill_from(b, &src, capacity, fill, user)`
(`putBytesFillFrom(pin, capacity, fill)`): the builder keeps the source across its allocation and
hands the fill valid views of both the source and the new Bytes. From
`test/support/DirectHarness.hpp`, which seals a `{ name : String, data : Bytes }` payload into a
record of the same shape (error checks left out):

```c
eco_value nameV, data;
eco_value_field(payload, "name", &nameV);
eco_value_field(payload, "data", &data);
char name[256];
eco_value_string_utf8(&nameV, name, sizeof name);   /* 1. read */
eco_handle hData;
eco_value_pin(&data, &hData);                       /* 2. pin */
const uint8_t* bytes; size_t n;
eco_value_bytes(&data, &bytes, &n);                 /*    (only n is used after this) */

eco_port* in = eco_port_get("sealedNamed");
eco_builder* b = eco_builder_new_direct(in);        /* 3. build: any call below may collect */
eco_begin_record(b);
eco_field(b, "name");
eco_put_string_utf8(b, name, strlen(name));
eco_field(b, "data");
eco_value src;
eco_handle_value(hData, &src);                      /* fresh at the call */
eco_put_bytes_fill_from(b, &src, n, seal_fill, NULL);   /* XORs `in` into `out` */
eco_end(b);
eco_port_send_builder(in, b);
```

**Where a direct builder is refused.** A direct builder works only on the eco thread, inside the
delivery that made it:

- Made outside a delivery, it is spent at once with `ECO_BUILD_NOT_IN_CALLBACK`. A subscribe-time
  flush (payloads kept before the first subscriber, handed over on the subscribing thread) is not a
  delivery, so a callback that may run in a flush should check `eco_in_delivery()`
  (`eco::inDelivery()`) or use a snapshot builder, which works everywhere.
- Used after its delivery has returned, or from another thread, every call fails with
  `ECO_BUILD_EXPIRED`. When the delivery returns, the runtime expires every direct builder it made
  and drops what they built. Free an unsent one on the eco thread (the C++ `Builder` does this when
  it is destroyed inside the callback).
- Called from inside a fill function (an emit's, or a builder's own `put_bytes_fill`) or a
  String segment callback, it fails with `ECO_BUILD_IN_FILL` and is spent: the memory being filled
  must not move.
- It is sent only to the port it was made for: `eco_port_send_builder` to another port refuses it
  (`ECO_BUILD_WRONG_PORT`, send result 2). It is never finished into an owned value:
  `eco_builder_finish` refuses it (`ECO_BUILD_DIRECT_FINISH`).

As with any builder, the first failure spends it and the send reports it. The value it sends is
queued like any other incoming payload and delivered once the current work has finished.

**When to use which.** Use a direct builder for an answer built inside the callback, the larger
the better: it saves one copy of the whole value. Use a snapshot builder on any other thread, in
code that also runs in a subscribe-time flush, or when it is simpler not to think about collections.

## Flags

A program's flags are a value of its flags type, `eco_flags_type()`, built like any other value
and given to `eco_app_start`, which only borrows it:

```cpp
eco::Builder f{eco::flagsType()};
f.record([&](eco::Builder& r) { r.field("name", "worker-1").field("limit", 100); });
eco::Owned flags = f.finish();
if (!flags) { std::fprintf(stderr, "%s\n", f.error().c_str()); return 1; }
if (eco::start(argc, argv, &flags) != 0) { std::fprintf(stderr, "%s\n", eco::lastError()); return 1; }
```

| given | flags type | result |
|---|---|---|
| NULL | `()` | `()` |
| NULL | `Maybe a` | `Nothing` |
| NULL | `Json.Value` | JSON `null` |
| NULL | any other | refused |
| anything | `()` | accepted and ignored |
| anything | none (`ECO_TYPE_NONE`: an eco/system program, whose `Environment` the program makes itself) | accepted and ignored |
| a value of the flags type | any | accepted |
| a value of another type | any other | refused |

Refused flags return `ECO_APP_ERR_BAD_FLAGS` before anything starts, with
`Problem with the flags given to your Elm program on initialization.` and the reason in
`eco_last_error()`, and the call does not count: the host may call again with other flags.

## Bytes

`Bytes` may sit anywhere in a value. Out, `eco_value_bytes` (`asBytes()`) reads it in place. In, a
builder copies it (`eco_put_bytes`, `putBytes`), lets a fill function write it straight into
snapshot memory (`eco_put_bytes_fill`, `putBytesFill`), so a reader never needs a buffer of its own,
or reads it in place from memory you lend (below, "Lending memory"). From `vault.cpp`, on a worker
thread:

```cpp
eco::Builder file{fileRead};
file.record([&](eco::Builder& r) {
    r.field("path", p);
    r.field("contents", [&](eco::Builder& c) {
        c.putBytesFill(size, [&](std::span<uint8_t> out) {
            return std::fread(out.data(), 1, out.size(), f);   // a short read gives a shorter Bytes
        });
    });
});
fileRead.send(std::move(file));
```

A port whose payload is a whole `Bytes` value (`eco_type_kind(eco_port_type(p)) == ECO_BYTES`) is
an ordinary value port, and also has two fast paths in:

- An **emit** (`eco_port_emit(port, capacity, fill, user)`, `Port::emit`) calls your fill function
  once to write the payload. Made inside an outgoing callback, on the eco thread, it writes straight
  into a new Bytes value in the program's heap: zero copies. Made anywhere else, or when the heap
  cannot supply the memory without a collection, it fills a buffer that the eco thread copies in
  once.
- **Send a buffer** (`eco_port_send_buffer(port, data, length, release, ctx)`, `Port::sendBuffer`):
  the buffer is lent. A large one (8 KiB or more, the heap's large-object threshold) is never copied:
  the program's Bytes value reads your buffer for as long as the program holds it, and `release(ctx)`
  comes after that, as for any lend (below). A small one is copied into the heap at delivery and
  released then. A payload dropped because the program stops is released then. With a NULL
  `release` the bytes are copied before the call returns. A refused send never calls `release`.

From `test/embed/bytes_host.cpp`, an outgoing Bytes read in place and emitted back reversed, from
inside the callback:

```cpp
eco::Subscription subscription = out.subscribe([&in](const eco::Value& bytes) {
    const std::span<const std::uint8_t> view = bytes.asBytes();
    const eco::EmitResult rc = in.emit(view.size(), [view](std::span<std::byte> dst) {
        for (std::size_t i = 0; i < view.size(); ++i) dst[i] = std::byte{view[view.size() - 1 - i]};
        return view.size();
    });
    if (rc != eco::EmitResult::Queued) std::printf("HOST emit failed: %d\n", static_cast<int>(rc));
});
```

An emit never collects, so the cursor and its span stay valid inside the fill. The fill takes a
`std::span<uint8_t>` or a `std::span<std::byte>` and returns the bytes written, as `std::size_t`, or
as `std::optional<std::size_t>` with `std::nullopt` to send nothing (`ECO_FILL_CANCEL` in C). An
exception thrown by the fill cancels the emit and is rethrown from `emit`. From a reader thread
(`host.cpp`):

```cpp
const eco::EmitResult rc = input.emit(kChunk, [&](std::span<std::byte> out) -> std::optional<std::size_t> {
    ssize_t n = ::read(STDIN_FILENO, out.data(), out.size());
    if (n <= 0) return std::nullopt;   // nothing is sent
    return static_cast<std::size_t>(n);
});
```

`std::vector<uint8_t>&&` goes to `Port::sendBuffer` as a lent buffer, freed at its release.

### Lending memory

A large `Bytes` or `String` can be lent instead of copied, at any position of any value: the
program reads your memory in place, wherever its value goes, and gives the memory back when it no
longer holds it.

```c
int eco_put_bytes_lent(eco_builder* b, const uint8_t* data, size_t n, eco_port_release release, void* ctx);
int eco_put_string_utf16_lent(eco_builder* b, const uint16_t* units, size_t n, eco_port_release release, void* ctx);
```

```cpp
std::vector<uint8_t> frame = camera.read();             // megabytes
const std::span<const uint8_t> view(frame);
b.field("pixels", [&](eco::Builder& p) { p.putBytesLent(view, std::move(frame)); });   // freed at the release
```

The contract:

- Keep the memory valid and unchanged until `release(ctx)` is called.
- The program decides when that is, not the message. A lent `Bytes` the program keeps in its model
  holds your memory for as long as it keeps it. So does an owned value that holds it (a retained one,
  or one you built and have not sent), and so does any copy of either: a retain of a lent value, and
  a value made from it in the heap, share your memory instead of copying it.
- When the call returns 0, `release` is called exactly once. When the call refuses (a wrong type, a
  NULL address with a length, a spent builder, snapshot space exhausted), `release` is never called,
  and the memory stays yours.
- `release` runs on the thread that let go last. When that was the program, or anything else on the
  eco thread, it runs from the eco thread's event loop, never inside a collection, a callback or a
  builder call. When it was an owned value you released on another thread, it runs on that thread,
  inside `eco_value_unref` (`Owned`'s destructor).
- Small payloads (under 8 KiB) are copied, and the memory released at once.
- With `ECO_CHECK_LENT=1` in the environment, lent memory is hashed when it is lent (for
  `eco_port_send_buffer`, at delivery) and again at its release; a difference stops the process with a
  message. It is a debugging aid: hashing costs a pass over the memory each time.

The heap counts lent bytes towards its collection triggers, so a program that drops lent values
lets them go about as soon as it would let go of copies. Each lent value costs the heap a 1 KiB
record besides its header.

Large bodies a snapshot builder writes (`eco_put_bytes_fill`, a long String) and large bodies a
retain copies take a chunk of snapshot memory of their own from 256 KiB, which the program takes
over when the value is delivered, instead of copying it: such a chunk stays allocated until the
program lets go of the value.

## Threading and callback rules

- A callback runs on the eco thread and the program waits for it. Do slow work elsewhere: retain
  what you need and hand it to a thread of your own.
- Inside a callback a host may read through cursors, retain, pin, build with a snapshot builder or
  a direct builder, send, emit, subscribe and unsubscribe, use port handles, and call
  `eco_app_stop` (`eco::stop`), which
  only sets the stop flag and briefly takes the scheduler's mutex to wake the loop, as a send does.
  It must not call `eco_app_start` or `eco_app_join`, which would wait for the eco thread itself.
- A borrowed cursor, and every pointer or span read through it, is valid only until the callback
  returns, and only until the next direct-builder call. Keep an owned value, or pin it for the rest
  of the delivery.
- Payloads sent before a port's first subscriber are kept, and handed to the first subscriber in
  order, on the thread that subscribes, with owned cursors. That *flush* is not a delivery
  (`eco_in_delivery()` is 0, `eco::inDelivery()` false): an emit made there takes the off-heap
  path, and a direct builder is refused. Once a port has had a subscriber, a payload sent while it has none is dropped.
- A subscriber runs until it is unsubscribed (`eco_port_unsubscribe_value`, or destroying the
  `eco::Subscription`). Its `destroy` function, and in C++ the callable itself, goes only once no
  delivery can reach it, never under a runtime lock. A delivery in progress on the eco thread may
  call it once more after an unsubscribe from another thread.
- An exception that leaves a C++ subscriber is caught at the boundary and handed to the callback
  error handler, `eco::setCallbackErrorHandler(std::function<void(const eco::Port&, const
  std::exception*)>)`, with a null pointer for an exception that is not a `std::exception`. The
  default prints the port and `what()` to stderr. The delivery goes on with the next subscriber.
- The scheduler's idle hook (`eco_set_idle_hook`) may run with the scheduler's lock held: it must
  not send, emit or stop the program.
- Call `eco_app_join` from a host thread, never from a callback. Once it returns, every subscriber
  call has returned too.
- Everything sent in is queued and delivered in order, after whatever the program is doing has
  finished, including a send made from inside a callback.

## Limits

- Snapshot space, where owned values and builders live, is a 64 GiB address-space reservation for
  all of them together. A build or a retain that does not fit fails with a reason
  (`ECO_BUILD_NO_SPACE`). Memory goes back as owned values are dropped.
- Retaining a slice of a larger String or Bytes keeps the whole underlying value.
- Retaining a large String or Bytes the heap owns copies its bytes; only a value that is already lent
  (or was handed over from a snapshot) is retained without a copy.
- A program whose ports or flags use `Char`, `Dict`, `Set`, a custom type or `Dynamic`, or `Bytes`
  inside another type, is native-only: the JavaScript backend rejects those payload types.

## The Node addon

A program built as a `.node` addon is driven from JavaScript with the JS backend's calls:

```js
const { Elm } = require("./main.node");
const app = Elm.Main.init({ flags: { name: "worker-1", limit: 100 } });
app.ports.logPort.subscribe(msg => console.log(msg));
app.ports.onP2PSend.send({ subjectId: 1, messageId: 2 });
await app.stop();   // resolves to the program's exit code once it has finished
```

The addon converts between JavaScript values and Elm values directly, by the port's or the flags'
type. For the types Elm allows on ports it gives and accepts exactly what the JS backend does, and
a value of the wrong shape throws, at the `send` or the `init`, an `Error` with the JS backend's
message (`Trying to send an unexpected type of value through port ...`, `Problem with the flags
given to your Elm program on initialization.`); refused flags start nothing, so `init` may be called
again.

| Elm | out (to JS) | in (from JS) |
|---|---|---|
| `Int`, `Float` | number | number (`Int`: integral, within the i64 range; `Float`: finite) |
| `Bool`, `String` | boolean, string | the same |
| `()` | `null` | `null` (flags of type `()`: anything) |
| `Maybe a` | `null` or the value | `null`/`undefined` or the value |
| `List`, `Array`, tuple | Array | Array (a tuple: at least its arity) |
| record | object | object with every field (extra fields ignored) |
| `Json.Value` | the JS value | any `JSON.stringify`-able value |
| `Bytes` | `Uint8Array` | `Uint8Array`, `ArrayBuffer` or `DataView` |
| `Char` *(native only)* | one-code-point string | the same |
| custom type *(native only)* | `{ $: "Ctor", a: [args] }` (no `a` without arguments) | the same |
| `Dict` *(native only)* | `Map` | `Map` |
| `Set` *(native only)* | `Set` | `Set` or Array |
| `Dynamic` *(native only)* | `{ type: "<printed type>", value }` | the same; `type` names a type of the program |

An outgoing `Bytes` is a `Uint8Array` over the owned value's own memory, which the array keeps
alive. An incoming whole-`Bytes` payload is copied once, then lent to the port. The native-only
conventions are exercised by `test/embed/native_values_host.js` against
`test/embed/NativeValuesService.elm`.

## Migrating from JSON ports

Earlier releases carried JSON text on every port and in the flags, and had a separate bytes
channel for ports whose payload is a whole `Bytes`. Both are gone; this is a breaking change to the
C ABI and the C++ layer.

**The port kind codes changed.** `eco_port_kind` now returns `ECO_PORT_UNREGISTERED` (0),
`ECO_PORT_IN` (1) or `ECO_PORT_OUT` (2). The old codes were `ECO_PORT_IN_JSON` 1,
`ECO_PORT_IN_BYTES` 2, `ECO_PORT_OUT_JSON` 3 and `ECO_PORT_OUT_BYTES` 4, so a host compiled
against the old header would read an outgoing port (2) as an incoming bytes port, silently.
Rebuild every host against the new header. Whether a port carries a whole `Bytes` is now its type:
`eco_type_kind(eco_port_type(port)) == ECO_BYTES`.

| deleted | use instead |
|---|---|
| `eco_app_start(argc, argv, const char* flags_json)` | `eco_app_start(argc, argv, const eco_owned_value* flags)`: build the flags for `eco_flags_type()` |
| `eco_port_send`, `eco_port_send_json` | a builder and `eco_port_send_builder`, or `eco_port_send_value` with an owned value |
| `eco_port_subscribe`, `eco_port_subscribe_json` | `eco_port_subscribe_value`, reading the payload through its cursor |
| `eco_port_unsubscribe`, `eco_port_unsubscribe_json` | `eco_port_unsubscribe_value` |
| `eco_port_send_bytes` | `eco_port_send_buffer` (lent or copied), `eco_port_emit`, or `eco_put_bytes_lent` in a builder |
| `eco_port_subscribe_bytes`, `eco_port_subscribe_borrowed` | `eco_port_subscribe_value`, then `eco_value_bytes` on the cursor |
| `eco_port_unsubscribe_bytes`, `eco_port_unsubscribe_borrowed` | `eco_port_unsubscribe_value` |
| `eco_borrowed_data`, `eco_borrowed_size` | `eco_value_bytes` |
| `eco_borrowed_retain` | `eco_value_retain` |
| `eco_owned_data`, `eco_owned_size` | `eco_value_root`, then `eco_value_bytes` |
| `eco_owned_ref`, `eco_owned_unref` | `eco_value_ref`, `eco_value_unref` |
| `eco_port_is_bytes` | `eco_type_kind(eco_port_type(port)) == ECO_BYTES` |
| `ECO_PORT_IN_JSON`, `ECO_PORT_IN_BYTES`, `ECO_PORT_OUT_JSON`, `ECO_PORT_OUT_BYTES` | `ECO_PORT_IN`, `ECO_PORT_OUT` (new values, above) |
| `eco_port_callback`, `eco_port_bytes_callback`, `eco_port_borrowed_callback` | `eco_value_callback` |
| `ECO_APP_ERR_FLAGS_UNSUPPORTED` | nothing returns it; the value stays reserved |
| C++ `eco::JsonOutPort`, `eco::BytesOutPort` | `eco::Port` and `subscribe([](const eco::Value&) { ... })` |
| C++ `eco::JsonInPort`, `eco::BytesInPort` | `eco::Port`: `send(eco::Builder&&)`, `send(eco::Owned)`, `sendBuffer`, `emit` |
| C++ `eco::BorrowedBytes`, `eco::OwnedBytes` | `eco::Value::asBytes()`, `eco::Value::retain()` and `eco::Owned` |
| C++ `eco::Buffer` | `Port::sendBuffer(std::vector<uint8_t>&&)`, or a span with a release function |
| C++ `enum eco::SendResult` | `struct eco::SendResult { SendCode code; std::string message; }` |

The JSON payload checks and the JSON entry points of the kernels (`eco_json_check_payload`,
`eco_json_run_on_utf8`, `eco_json_encode_utf8`) and the `__eco_flags_schema` constant are gone
too; the program's type graph and flags type are in `__eco_program_info`. A host that has JSON
text to hand to a program converts it to builder calls by the port's type (`test/support/
EcoJsonDriver.hpp` is one such converter, used by Eco's own test hosts), or gives the program a
`Json.Value` port and builds the JSON with the `eco_json_*` calls. Bytes may now sit anywhere in a
native payload or in flags, so the compile errors that refused them are gone as well.
