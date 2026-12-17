//===- EcoUnitLoweringKey.h - Key lines of lowering requests --------------===//
//
// The key lines of the eco-run object cache that come from the lowering
// structs (plans/eco-run-jit-13-warm-start-cache.md, Design 4.2 and 4.3).
// Every field of `ObjectLoweringOptions`, `UnitRequest` and
// `EcoObjectCodegenOptions` is either keyed or named as not keyed, and
// EcoUnitLoweringKey.cpp asserts each struct's field count (with
// `EcoBackendJob`'s, which `lowerUnitModule` fills), so a new field cannot
// change objects without reaching the key. An option that reaches lowering
// must go through one of these structs.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_UNIT_LOWERING_KEY_H
#define ECO_JIT_UNIT_LOWERING_KEY_H

#include "EcoBackend.h"
#include "EcoObjectLowering.h"
#include "EcoUnitLowering.h"

#include <string>

namespace eco::jit {

// The version of the lazy units' call forms (`applyLazyCallForms` in
// EcoBackend.cpp: calls between units through slots, runtime calls through the
// GOT, hidden import copies). They are the same at every level and change
// every unit object, so the engine key names them; raise it when they change.
inline constexpr unsigned kLazyCallFormsVersion = 1;

// Appends one "name=value\n" line per field of `options` that changes a
// unit's object (Design 4.2). Returns false, appending nothing, when
// `options` asks for a side output.
bool appendObjectLoweringKey(const eco::ObjectLoweringOptions &options, std::string &out);

// Appends "codegen.<field>=value\n" per field of `codegen` (Design 4.2), and
// the "lazy-call-forms=<kLazyCallFormsVersion>" line.
void appendCodegenKey(const eco::EcoObjectCodegenOptions &codegen, std::string &out);

// Appends the lines of every argument of `lowerUnitModule` other than the
// module (Design 4.3): the module name, the owned names in member order and
// the nested `lowering.<field>` lines.
void appendUnitRequestKey(const eco::UnitRequest &request, std::string &out);

} // namespace eco::jit

#endif // ECO_JIT_UNIT_LOWERING_KEY_H
