//===- MarkdownExports.cpp - Elm.Kernel.Markdown (elm-explorations/markdown) ----===//
//
// The native kernel of elm-explorations/markdown 1.0.0, `Markdown.toHtmlWith`
// (plans/eco-0.3.0-elm-explorations-07-markdown-kernel.md, M1). The package's JavaScript kernel renders
// with `marked` into the `innerHTML` of a virtual-dom widget; natively there is neither a DOM nor raw
// markup in a node (VDOM_005), so this kernel returns an ordinary virtual-dom tree instead:
// `Element "div"` with the caller's facts as given and children built from the parse.
//
// MarkdownTree.cpp parses (md4c) into a plain C++ tree with no heap access; this file only reads the
// options and copies that tree onto the heap. The JVM twin is eco.kernel.explorations.markdown.Markdown;
// both build the same tree (JVM_KERN_002).
//
// Rooting. The markdown String is copied into C++ memory before anything allocates. The caller's fact
// list, and every heap value built and not yet linked into its parent, live in one `RootedSlots` buffer,
// read back from it after each GC point. The copy walks the C++ tree with an explicit stack, children
// before their parent (post-order): when an element's children are done, they are the last slots of the
// buffer; the element's kid list, its attribute facts and its tag are built from them, the node replaces
// them. The C++ stack depth does not grow with the document's nesting.
//
//===----------------------------------------------------------------------===//

#include "ExplorationsKernelExports.h"
#include "ExportHelpers.hpp"
#include "KernelExports.h"
#include "markdown/MarkdownTree.hpp"
#include "allocator/Heap.hpp"
#include "allocator/HeapHelpers.hpp"
#include "allocator/RootedSlots.hpp"
#include "allocator/StringOps.hpp"

#include <cstddef>
#include <string>
#include <vector>

using namespace Elm;
using namespace Elm::Kernel;
using Eco::Markdown::MdNode;
using Eco::Markdown::MdOptions;

namespace {

/// Returns the heap handle that the kernel word `h` carries.
HPointer dec(HPtr h) { return Export::decode(h.toBits()); }
/// Returns the kernel word for the heap handle `h`.
HPtr enc(HPointer h) { return HPtr::fromBits(Export::encode(h)); }

/// Returns the Bool in the boxed field `field` of a record.
bool boolField(const Record* r, size_t field) {
    return Export::decodeBoxedBool(Export::encode(r->values[field].p));
}

/// Reads `Markdown.Options`: a record whose fields are, by index in alphabetical order,
/// defaultHighlighting (ignored, M5), githubFlavored (`Maybe { breaks : Bool, tables : Bool }`), sanitize
/// and smartypants. Allocates nothing.
MdOptions readOptions(HPtr options) {
    const Record* opts = static_cast<const Record*>(Export::toPtr(options.toBits()));
    MdOptions o;
    const void* gfm = Export::toPtr(Export::encode(opts->values[1].p));
    o.gfm = gfm != nullptr;
    if (gfm != nullptr) {
        const Custom* just = static_cast<const Custom*>(gfm);
        const Record* flags = static_cast<const Record*>(Export::toPtr(Export::encode(just->values[0].p)));
        o.breaks = boolField(flags, 0);
        o.tables = boolField(flags, 1);
    }
    o.sanitize = boolField(opts, 2);
    o.smartypants = boolField(opts, 3);
    return o;
}

/// Returns a new String of the UTF-8 `s`. A GC point.
HPointer str(const std::string& s) { return alloc::allocStringFromUTF8(s); }

/// The heap copy of an `MdNode` tree (see the header comment for the rooting).
class HeapBuilder {
public:
    explicit HeapBuilder(HPtr factList) : slots_(64) { slots_.push(dec(factList)); }

    /// Returns `div facts kids`, with the kids built from the children of `root`.
    HPtr build(const MdNode& root) {
        struct Frame {
            const MdNode* node;
            size_t next; ///< The index of the next child to visit.
            size_t base; ///< The slot of this element's first built child.
        };
        std::vector<Frame> stack;
        stack.push_back({&root, 0, slots_.size()});
        while (true) {
            Frame& f = stack.back();
            if (f.next < f.node->kids.size()) {
                const MdNode& kid = f.node->kids[f.next++];
                if (kid.kind == MdNode::Text) {
                    HPointer s = str(kid.text);
                    slots_.push(dec(Elm_Kernel_VirtualDom_text(enc(s))));
                } else {
                    stack.push_back({&kid, 0, slots_.size()});
                }
                continue;
            }
            // Every child of f.node is built, in slots [f.base, size).
            const MdNode* node = f.node;
            size_t base = f.base;
            stack.pop_back();
            if (stack.empty()) {
                return enc(element("div", nullptr, base, kFacts));
            }
            HPointer built = element(node->tag, &node->attrs, base, kNone);
            slots_.truncate(base);
            slots_.push(built);
        }
    }

private:
    static constexpr size_t kNone = ~size_t{0};
    /// The slot of the caller's fact list.
    static constexpr size_t kFacts = 0;

    /// Returns a new element `tag` whose kids are slots [base, size) and whose facts are `attrs` as
    /// attributes, or, when `factsSlot` is a slot, the list in it. Leaves the slots from `base` on.
    HPointer element(const std::string& tag, const std::vector<std::pair<std::string, std::string>>* attrs,
                     size_t base, size_t factsSlot) {
        size_t end = slots_.size();
        // The kid list, built from the last kid back.
        size_t kids = slots_.size();
        slots_.push(alloc::listNil());
        for (size_t i = end; i > base; i--) {
            Unboxable head;
            head.p = slots_[i - 1];
            HPointer cell = alloc::cons(head, slots_[kids], true);
            slots_[kids] = cell;
        }
        // The facts: the caller's, or a list of Attribute facts in the order of `attrs`.
        size_t facts = factsSlot;
        if (facts == kNone) {
            facts = slots_.size();
            slots_.push(alloc::listNil());
            if (attrs != nullptr) {
                for (size_t i = attrs->size(); i > 0; i--) {
                    const auto& [key, value] = (*attrs)[i - 1];
                    size_t k = slots_.size();
                    slots_.push(str(key));
                    HPointer v = str(value);
                    HPointer fact = dec(Elm_Kernel_VirtualDom_attribute(enc(slots_[k]), enc(v)));
                    slots_.truncate(k);
                    Unboxable head;
                    head.p = fact;
                    HPointer cell = alloc::cons(head, slots_[facts], true);
                    slots_[facts] = cell;
                }
            }
        }
        HPointer t = str(tag);
        return dec(Elm_Kernel_VirtualDom_node(enc(t), enc(slots_[facts]), enc(slots_[kids])));
    }

    alloc::RootedSlots slots_;
};

} // namespace

extern "C" {

HPtr Elm_Kernel_Markdown_toHtml(HPtr options, HPtr factList, HPtr markdown) {
    MdOptions o = readOptions(options);
    std::string text = StringOps::toStdString(Export::toPtr(markdown.toBits()));
    MdNode root = Eco::Markdown::renderMarkdown(text, o);
    HeapBuilder builder(factList);
    return builder.build(root);
}

} // extern "C"
