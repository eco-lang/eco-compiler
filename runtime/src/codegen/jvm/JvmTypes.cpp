//===- JvmTypes.cpp - Eco SSA types on the JVM ------------------------------===//

#include "JvmTypes.h"

#include "../dialect/EcoDialect.h"

#include "llvm/Support/raw_ostream.h"

namespace eco::jvm {

std::optional<SsaKind> ssaKind(mlir::Type t) {
    if (!t) {
        return std::nullopt;
    }
    if (t.isInteger(64)) {
        return SsaKind::I64;
    }
    if (t.isF64()) {
        return SsaKind::F64;
    }
    if (t.isInteger(32)) {
        return SsaKind::I32;
    }
    if (t.isInteger(1)) {
        return SsaKind::I1;
    }
    // JVM_SPAN_001: a cursor of a span family the lowering implements is an int position (the bytes
    // family, u8; EcoToJvmSpan.cpp). Any other cursor stays unsupported.
    if (auto c = llvm::dyn_cast<::eco::SpanCursorType>(t)) {
        if (c.getFamily() == ::eco::SpanFamily::Bytes && c.getElem() == ::eco::SpanElem::U8) {
            return SsaKind::I32;
        }
        return std::nullopt;
    }
    // D4: SSA aggregates are the heap objects themselves.
    if (llvm::isa<::eco::ValueType, ::eco::Tuple2Type, ::eco::Tuple3Type, ::eco::RecordType, ::eco::CustomType,
                  ::eco::ConsType>(t)) {
        return SsaKind::Ref;
    }
    return std::nullopt;
}

JType jtypeOf(SsaKind k) {
    switch (k) {
    case SsaKind::I64:
        return JType::Long;
    case SsaKind::F64:
        return JType::Double;
    case SsaKind::I32:
    case SsaKind::I1:
        return JType::Int;
    case SsaKind::Ref:
        return JType::Ref;
    }
    return JType::Ref;
}

const char *descOf(SsaKind k) {
    switch (k) {
    case SsaKind::I64:
        return "J";
    case SsaKind::F64:
        return "D";
    case SsaKind::I32:
    case SsaKind::I1:
        return "I";
    case SsaKind::Ref:
        return rt::ObjDesc;
    }
    return rt::ObjDesc;
}

std::string typeStr(mlir::Type t) {
    std::string s;
    llvm::raw_string_ostream os(s);
    if (t) {
        t.print(os);
    } else {
        os << "<null type>";
    }
    return s;
}

} // namespace eco::jvm
