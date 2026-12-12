//===- JvmTypeTable.cpp - Serialising eco.type_table for the JVM runtime ----===//
//
// Writes the module's eco.type_table as the text payload of
// design_docs/jvm-backend/type-table-format.md: a mechanical transcription of
// the op's attributes (types, fields, ctors, func_args, strings, type_meta),
// one line per inner array or element, which eco.runtime.TypeTable.register
// parses. An element of an unexpected shape is an error naming the attribute.
//
//===----------------------------------------------------------------------===//

#include "EcoToJvmModule.h"

#include "mlir/IR/BuiltinAttributes.h"

namespace eco::jvm {

namespace {

// Appends "<name> <count>\n" and one line per inner integer array.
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
