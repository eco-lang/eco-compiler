// A compiled Elm program reaches the code generators as MLIR. The operations and types specific to Elm are in a dialect
// named `eco`, used beside MLIR's standard dialects, and this component is what lets C++ code load that dialect and
// name its types.
//
// The dialect is defined in TableGen, in `Ops.td` and the files it includes. TableGen writes the C++ classes into the
// build tree, and this header only includes them: the dialect class `eco::EcoDialect`, the enumerations, and the types.
// The operation classes are in `EcoOps.h`. Loading the dialect into an `MLIRContext` registers both the types and the
// operations. Two back ends link the library this component is in: the native one, which produces machine code through
// LLVM, and the JVM one, which produces Java classes. Because the JVM one uses it too, nothing here may depend on
// LLVM IR.
//
// The types fall into three kinds.
//
// `!eco.value` (`eco::ValueType`) is an Elm value in its boxed form: a reference to a heap object, or a constant
// such as `True`.
//
// The aggregates list the fields of an Elm value, which `!eco.value` hides: `!eco.tuple2`, `!eco.tuple3`,
// `!eco.record`, `!eco.custom` for the fields of a constructor without its tag, `!eco.cons` for a list cell, and
// `!eco.closure_env` for the values a closure captures, without its function or arity. An aggregate type describes an
// SSA value, such as an operand or result of an operation. It lists the types of the fields and says nothing about how
// they are stored in the heap. How an aggregate is represented is up to the back end. The native one makes it an LLVM
// struct, which `eco.to_heap`, or `eco.make.closure` for a closure environment, copies into a new heap object. The JVM
// one uses a heap object from the start, and does not support closure environments.
//
// `!eco.span.cursor` (`eco::SpanCursorType`) is a position in a span, which is a run of elements inside one object,
// together with the end of that span. Its two parameters are enumerations: the family of the object, such as `bytes`
// or `array`, and the element the span holds, such as `u8`.

#ifndef ECO_ECODIALECT_H
#define ECO_ECODIALECT_H

#include "mlir/IR/BuiltinTypes.h"
#include "mlir/IR/Dialect.h"
#include "mlir/IR/DialectImplementation.h"
#include "mlir/IR/Types.h"

#include "eco/EcoDialect.h.inc"

// The enumerations come before the types because `SpanCursorType` takes two of them as parameters. Their generated
// functions that are not inline are defined in `EcoOps.cpp`.
#include "eco/EcoEnums.h.inc"

#define GET_TYPEDEF_CLASSES
#include "eco/EcoTypes.h.inc"

#endif // ECO_ECODIALECT_H
