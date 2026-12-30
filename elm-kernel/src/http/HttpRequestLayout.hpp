//===- HttpRequestLayout.hpp - Slots of elm/http's Request record ----------===//
//
// elm/http describes a request as an Elm record. C++ code reads a record's
// fields by slot number, and the compiler, not the Elm source, decides which
// field has which slot. This header gives the numbers for that record.
//
// The record, as elm/http 2.0.0 passes it to `Http.toTask` and hands it to its
// effect manager in a `Request` command, is:
//
//   { allowCookiesFromOtherDomains : Bool, body : Body, expect : Expect msg,
//     headers : List Header, method : String, timeout : Maybe Float,
//     tracker : Maybe String, url : String }
//
// For a request made as a Task, `expect` holds a `Resolver x a` instead.
//
// A slot is an index into `values`, the array of fields in the heap's `Record`.
// The compiler places the unboxed fields first and the boxed ones after them,
// each group in name order. An unboxed field holds the bits of an Int, Float or
// Char; a boxed one holds a heap word, which refers to an object or is a
// constant such as `True`. No field here is itself an Int, Float or Char (the
// timeout's Float is inside a `Maybe`), so all are boxed and the slots follow
// the name order shown above.
//
// Nothing in this header checks the numbers against the Elm declaration. They
// must be changed by hand if the record's fields or the compiler's layout rule
// change, and so must the copy of them in the JVM kernel's `HttpKernel.java`.
//
//===----------------------------------------------------------------------===//

#ifndef ELM_KERNEL_HTTP_REQUEST_LAYOUT_HPP
#define ELM_KERNEL_HTTP_REQUEST_LAYOUT_HPP

namespace Elm::Kernel::HttpRequestLayout {

/// The slot of `allowCookiesFromOtherDomains`, a Bool, which is a heap word and not a raw bit.
inline constexpr int REQ_ALLOW_COOKIES = 0;
/// The slot of `body`.
inline constexpr int REQ_BODY    = 1;
/// The slot of `expect`, which is an `Expect msg`, or a `Resolver x a` for a request made as a Task.
inline constexpr int REQ_EXPECT  = 2;
/// The slot of `headers`.
inline constexpr int REQ_HEADERS = 3;
/// The slot of `method`.
inline constexpr int REQ_METHOD  = 4;
/// The slot of `timeout`, a `Maybe Float`.
inline constexpr int REQ_TIMEOUT = 5;
/// The slot of `tracker`, a `Maybe String`.
inline constexpr int REQ_TRACKER = 6;
/// The slot of `url`.
inline constexpr int REQ_URL     = 7;
/// The number of fields, and so of slots, in the record.
inline constexpr int REQ_FIELD_COUNT = 8;

// This compares the constants only with literals, so it cannot notice a change
// in elm/http. It makes an edit to one of these four fail to compile, as a
// reminder to check every reader of the record against the new layout.
static_assert(REQ_EXPECT == 2 && REQ_TRACKER == 6 && REQ_URL == 7 &&
              REQ_FIELD_COUNT == 8,
              "elm/http Request record slots are its fields in name order");

} // namespace Elm::Kernel::HttpRequestLayout

#endif // ELM_KERNEL_HTTP_REQUEST_LAYOUT_HPP
