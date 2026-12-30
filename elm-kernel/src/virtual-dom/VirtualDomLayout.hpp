//===- VirtualDomLayout.hpp - Heap layout of native VirtualDom values -------===//
//
// In a native program, C++ code and Elm code read the same VirtualDom objects, and this header names the
// constructors and fields of those objects for the C++ side.
//
// A VirtualDom value is a node of a page (an `Html msg` or `Svg msg`) or a fact, which is one attribute, property,
// style or event handler of an element. Elm code can look inside one by asking for it, with `Html.Dom.fromHtml` or
// `Html.Dom.fromAttribute`, as an `Html.Dom.Node` or `Html.Dom.Fact`. `system-kernel/src/Html/Dom.elm` declares those
// types with their constructors exposed. Those functions convert nothing, so the C++ code must use the layout that the
// Elm compiler gives the two types:
//
//   - a value is a `Custom` object, and its `ctor` is the zero-based position of its constructor in the declaration;
//   - its fields are the constructor's arguments, in order;
//   - every field is boxed: it holds a heap word, which may be an embedded constant such as `Nothing` or the empty
//     list.
//
// The constants below are those constructor indices and field indices. The field indices are for reading a value. The
// functions in `VirtualDomExports.cpp` that build one use the constructor indices, but list the fields in order without
// naming their indices. So a change to the two types in `Dom.elm` may need a change both here and there, and the C++
// compiler cannot check that they agree. The Elm test `DomLayoutTest.elm` reads values that those functions built, so
// it covers the constructor indices and most of the order in which they list fields. It leaves most of the field
// indices below unchecked.
//
// Two field types are only placeholders in `Dom.elm`. A `Tagger` is really the function given to `Html.map` or
// `Html.Attributes.map`, which converts messages, and a `Handler` is really a `VirtualDom.Handler`.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_VIRTUALDOMLAYOUT_H
#define ECO_VIRTUALDOMLAYOUT_H

#include "allocator/Heap.hpp"

namespace Elm::Kernel::VirtualDom {

// Constructor indices of `Html.Dom.Node`.
inline constexpr u16 NODE_TEXT          = 0;  ///< The index of `Text String`, a text node.
inline constexpr u16 NODE_ELEMENT       = 1;  ///< The index of `Element (Maybe String) String (List Fact) (List Node)`.
inline constexpr u16 NODE_KEYED_ELEMENT = 2;  ///< The index of `KeyedElement`: `Element` with `(key, Node)` children.
inline constexpr u16 NODE_MAPPED        = 3;  ///< The index of `Mapped Tagger Node`, a node made with `Html.map`.

// Constructor indices of `Html.Dom.Fact`.
inline constexpr u16 FACT_ATTRIBUTE    = 0;   ///< The index of `Attribute key value`.
inline constexpr u16 FACT_ATTRIBUTE_NS = 1;   ///< The index of `AttributeNS namespace key value`.
inline constexpr u16 FACT_PROPERTY     = 2;   ///< The index of `Property key value`, a DOM property.
inline constexpr u16 FACT_STYLE        = 3;   ///< The index of `Style key value`, a CSS property.
inline constexpr u16 FACT_EVENT        = 4;   ///< The index of `Event name handler taggers`.

// Field indices, in groups of constructors that share them.

/// The fields of `Element` and `KeyedElement`: the namespace, a `Maybe String` that is `Nothing` for an HTML element;
/// the tag name; the list of facts; and the list of children, which for `KeyedElement` are `(key, Node)` tuples.
inline constexpr u32 EL_NS = 0, EL_TAG = 1, EL_FACTS = 2, EL_KIDS = 3;
/// The fields of `Mapped`: the tagger, and the node it wraps.
inline constexpr u32 MAPPED_TAGGER = 0, MAPPED_NODE = 1;
/// The one field of `Text`: its String, not escaped.
inline constexpr u32 TEXT_STRING = 0;
/// The fields of `Attribute`, `Property` and `Style`: the name, a String; and the value, which is a JSON value for
/// `Property` and a String for the other two.
inline constexpr u32 FACT_KEY = 0, FACT_VALUE = 1;
/// The fields of `AttributeNS`, all Strings. The name and value are not at the indices `FACT_KEY` and `FACT_VALUE`.
inline constexpr u32 NS_NAMESPACE = 0, NS_KEY = 1, NS_VALUE = 2;
/// The fields of `Event`: the event name, the handler, and the list of taggers. `Html.Attributes.map` puts its function
/// at the front of the list, so the last tagger in the list is the first to apply to a message.
inline constexpr u32 EV_NAME = 0, EV_HANDLER = 1, EV_TAGGERS = 2;

} // namespace Elm::Kernel::VirtualDom

#endif // ECO_VIRTUALDOMLAYOUT_H
