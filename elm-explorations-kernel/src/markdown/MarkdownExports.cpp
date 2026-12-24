//===- MarkdownExports.cpp - Elm.Kernel.Markdown (elm-explorations/markdown) ----===//
//
// `Markdown.toHtmlWith` has to give Elm code a virtual-dom node that shows a markdown text. The package's JavaScript
// kernel makes a custom node that, when drawn, sets the `innerHTML` of a `div` to HTML text. Here there is no DOM to
// draw into, and no kind of node holds HTML text, so the kernel in this file builds ordinary nodes: a `div` element,
// with the elements and texts of the document below it.
//
// An Elm `Attribute` is called a *fact* here. It is an attribute, a property, a style or an event handler of a node.
// The caller's facts for the `div` may be of any of these kinds. Those made from the document are all attributes,
// `class` and `style` included.
//
// `MarkdownTree.hpp` does the parsing, and gives a tree of C++ objects without touching the Elm heap. What is left for
// this file is to read the options and to copy that tree to the heap.
//
// The care in the copy is for the garbage collector. Most steps allocate on the Elm heap, and an allocation may move
// the objects built so far. The caller's list of facts, and the nodes that have no parent yet, are therefore kept in
// the slots of one `RootedSlots`, which the collector corrects, and are read from there again after an allocation.
//
// Children are built before their parent. When the last child of an element is done, the element's children are the
// last slots. The element is built from them and, unless it is the `div`, takes their place. The elements still open
// are on an explicit stack, so the copy does not recurse, however deeply the document is nested. Destroying the C++
// tree afterwards does.
//
// The JVM backend's twin of this file is `eco.kernel.explorations.markdown.Markdown`, which must build the same nodes.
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

/// Returns the Bool in field `field` of `r`. The field must hold a Bool, which is not checked.
bool boolField(const Record* r, size_t field) {
    return Export::decodeBoxedBool(Export::encode(r->values[field].p));
}

/// Returns the settings in `options`, a record of the Elm type `Markdown.Options`. Allocates nothing on the Elm heap.
///
/// The fields are read by index. A record's boxed fields are in alphabetical order, and all of these are boxed:
/// `defaultHighlighting`, which is ignored, `githubFlavored`, `sanitize` and `smartypants`. `githubFlavored` is a
/// Maybe of a record with the boxed fields `breaks` and `tables`. If it is `Nothing`, `gfm`, `breaks` and `tables`
/// are all false.
MdOptions readOptions(HPtr options) {
    const Record* opts = static_cast<const Record*>(Export::toPtr(options.toBits()));
    MdOptions o;
    // Null for `Nothing`, which is a constant with no object behind it.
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

/// Returns a String holding the text of the UTF-8 bytes `s`. May run a collection.
HPointer str(const std::string& s) { return alloc::allocStringFromUTF8(s); }

/// A builder of virtual-dom nodes on the Elm heap from an `MdNode` tree.
///
/// It keeps the caller's list of facts and the nodes that have no parent yet alive and current across collections.
/// The rules of `RootedSlots` about threads and nesting therefore apply to it. It cannot be copied or moved.
class HeapBuilder {
public:
    /// Creates a builder whose `div` will have the facts in the Elm list `factList`. The word must be current: no
    /// collection may have run since the caller obtained it.
    explicit HeapBuilder(HPtr factList) : slots_(64) { slots_.push(dec(factList)); }

    /// Returns a `div` element with the facts given to the constructor, whose children are built from the children of
    /// `root`. The tag and attributes of `root` itself are ignored.
    ///
    /// Many steps may run a collection. The result is not a root, so it may be stale after the next collection.
    HPtr build(const MdNode& root) {
        // An element whose children are being built.
        struct Frame {
            const MdNode* node; // Never null. Points into the tree under `root`.
            size_t next;        // The index of the next child to visit.
            size_t base;        // The slot of the first built child, if there is one.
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
            // Every child of `f.node` is built, in the slots from `f.base` on.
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
    /// The `factsSlot` that stands for no slot.
    static constexpr size_t kNone = ~size_t{0};
    /// The slot of the caller's list of facts.
    static constexpr size_t kFacts = 0;

    /// Returns a new element named `tag` whose children are the nodes in the slots from `base` on, in that order.
    ///
    /// If `factsSlot` is `kNone`, the element has the attributes `attrs`, in their order, or none if `attrs` is null.
    /// Otherwise it has the list of facts in slot `factsSlot`, and `attrs` is ignored.
    ///
    /// May run a collection, and the result is not a root. The children stay in their slots, with one or two working
    /// slots after them, so the caller must drop the slots from `base` on before it builds a sibling.
    HPointer element(const std::string& tag, const std::vector<std::pair<std::string, std::string>>* attrs,
                     size_t base, size_t factsSlot) {
        size_t end = slots_.size();
        // `kids` is the slot of the list of children, which is built from the last child back.
        size_t kids = slots_.size();
        slots_.push(alloc::listNil());
        for (size_t i = end; i > base; i--) {
            Unboxable head;
            head.p = slots_[i - 1];
            HPointer cell = alloc::cons(head, slots_[kids], true);
            slots_[kids] = cell;
        }
        // `facts` is the slot of the list of facts. For `kNone`, a slot is added here and the list is built in it.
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

    // Slot `kFacts`, then the built nodes that have no parent yet, then the working slots of `element`.
    alloc::RootedSlots slots_;
};

} // namespace

extern "C" {

HPtr Elm_Kernel_Markdown_toHtml(HPtr options, HPtr factList, HPtr markdown) {
    // Nothing before `HeapBuilder` allocates on the Elm heap, so `factList` is still current when it is rooted.
    MdOptions o = readOptions(options);
    std::string text = StringOps::toStdString(Export::toPtr(markdown.toBits()));
    MdNode root = Eco::Markdown::renderMarkdown(text, o);
    HeapBuilder builder(factList);
    return builder.build(root);
}

} // extern "C"
