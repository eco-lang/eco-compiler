//===- JvmTypeTable.cpp - Serialising eco.type_table for the JVM runtime ----===//
//
// Defines `typeTablePayload` (EcoToJvmModule.h).
//
// The text is parsed by hand-written Java, `eco.runtime.TypeTable`, which rejects a first line or a section name that
// it does not know. So a new section, or a change to the first line or to a section's name, needs a matching change
// there. A change to the form of a section's lines needs one too, unless the parser already reads the new form. The
// parser accepts the sections in any order. That parser splits the whole text into lines before it looks at any
// section, and uses the count on a section's first line to find where the section ends. So the count must equal the
// number of lines written for that section, and the line of an element must contain no line feed except the one that
// ends it.
//
//===----------------------------------------------------------------------===//

#include "EcoToJvmModule.h"

#include "mlir/IR/BuiltinAttributes.h"

namespace eco::jvm {

namespace {

/// Appends to `out` the section called `name` for `a`, an array of integer arrays: a line with `name` and the number of
/// inner arrays, then a line for each inner array with its integers separated by spaces.
///
/// `a` and `name` must not be null. Each integer must be signless and at most 64 bits wide, which is not checked, and
/// is written as a signed number, so an `i1` holding `true` is written as -1. Returns whether it succeeded. If `a` is
/// not an array, an element of `a` is not an array, or an element of an inner array is not an integer, it sets `err`
/// to a message that names the attribute as `name`, and leaves in `out` what was appended before the error.
bool intRows(mlir::Attribute a, const char *name, std::string &out, std::string &err) {
    auto arr = llvm::dyn_cast<mlir::ArrayAttr>(a);
    if (!arr) {
        err = "eco.type_table attribute '" + std::string(name) + "' is not an array";
        return false;
    }
    out += std::string(name) + " " + std::to_string(arr.size()) + "\n";
    for (mlir::Attribute row : arr) {
        auto inner = llvm::dyn_cast<mlir::ArrayAttr>(row);
        if (!inner) {
            err = "eco.type_table attribute '" + std::string(name) + "' has an entry that is not an array";
            return false;
        }
        bool first = true;
        for (mlir::Attribute e : inner) {
            auto i = llvm::dyn_cast<mlir::IntegerAttr>(e);
            if (!i) {
                err = "eco.type_table attribute '" + std::string(name) + "' has a non-integer element";
                return false;
            }
            if (!first) {
                out += ' ';
            }
            first = false;
            out += std::to_string(i.getInt());
        }
        out += '\n';
    }
    return true;
}

} // namespace

bool typeTablePayload(mlir::Operation *op, std::string &out, std::string &err) {
    out = "ecotypetable 1\n";
    if (!op) {
        return true;
    }
    if (auto a = op->getAttr("types"); a && !intRows(a, "types", out, err)) {
        return false;
    }
    if (auto a = op->getAttr("fields"); a && !intRows(a, "fields", out, err)) {
        return false;
    }
    if (auto a = op->getAttr("ctors"); a && !intRows(a, "ctors", out, err)) {
        return false;
    }
    if (auto a = op->getAttr("func_args")) {
        auto arr = llvm::dyn_cast<mlir::ArrayAttr>(a);
        if (!arr) {
            err = "eco.type_table attribute 'func_args' is not an array";
            return false;
        }
        out += "func_args " + std::to_string(arr.size()) + "\n";
        for (mlir::Attribute e : arr) {
            auto i = llvm::dyn_cast<mlir::IntegerAttr>(e);
            if (!i) {
                err = "eco.type_table attribute 'func_args' has a non-integer element";
                return false;
            }
            out += std::to_string(i.getInt()) + "\n";
        }
    }
    if (auto a = op->getAttr("strings")) {
        auto arr = llvm::dyn_cast<mlir::ArrayAttr>(a);
        if (!arr) {
            err = "eco.type_table attribute 'strings' is not an array";
            return false;
        }
        out += "strings " + std::to_string(arr.size()) + "\n";
        for (mlir::Attribute e : arr) {
            auto s = llvm::dyn_cast<mlir::StringAttr>(e);
            if (!s) {
                err = "eco.type_table attribute 'strings' has a non-string element";
                return false;
            }
            // Going byte by byte is safe in UTF-8, where no byte of a multi-byte character equals an ASCII character.
            for (char c : s.getValue()) {
                if (c == '\\') {
                    out += "\\\\";
                } else if (c == '\n') {
                    out += "\\n";
                } else if (c == '\r') {
                    out += "\\r";
                } else {
                    out += c;
                }
            }
            out += '\n';
        }
    }
    if (auto a = op->getAttr("type_meta"); a && !intRows(a, "type_meta", out, err)) {
        return false;
    }
    return true;
}

} // namespace eco::jvm
