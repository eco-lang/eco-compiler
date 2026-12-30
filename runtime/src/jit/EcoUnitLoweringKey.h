//===- EcoUnitLoweringKey.h - Key lines of lowering requests --------------===//
//
// `eco-run` keeps the objects it compiles in a cache, and an object may be
// reused only for a lowering that would make the same object again. Every
// setting that can change an object must therefore be part of the key the
// object is stored under. This component writes the settings that lowering
// takes from its option structs into that key, and makes it hard to add one
// and forget the key.
//
// A setting enters a key as a key line, `<name>=<value>` with a newline at the
// end. There are two sets of them. The lines of `ObjectLoweringOptions` and
// `EcoObjectCodegenOptions` hold for a whole run and go into the engine key (see
// `eco::run::cache::EngineInputs`). The lines of a `UnitRequest` describe one
// lowering and go into the key of one object (see `eco::run::cache::entryKey`).
//
// Each field of these structs either has a key line or is named in
// EcoUnitLoweringKey.cpp as one that needs none, with the reason. That file also
// asserts the number of fields of each, and of the structs that `lowerUnitModule`
// fills for the backend, so adding a field stops the build until someone has
// decided about it. This works only for a setting that is a field of one of those
// structs, so an option that reaches lowering must go through one. Environment
// variables whose names start with `ECO_` are the exception: the engine key deals
// with them separately (see `eco::run::cache::classifyEnv`).
//
//===----------------------------------------------------------------------===//

#ifndef ECO_JIT_UNIT_LOWERING_KEY_H
#define ECO_JIT_UNIT_LOWERING_KEY_H

#include "EcoBackend.h"
#include "EcoObjectLowering.h"
#include "EcoUnitLowering.h"

#include <string>

namespace eco::jit {

/// The version of the lazy call forms, which are the ways in which a direct call
/// in a JIT unit's code reaches a function that its object does not define: a
/// function of the program through its slot, also where the object has a hidden
/// import copy of it, and any other function, such as one of the runtime, the
/// kernels or the C library, through the GOT.
///
/// `applyLazyCallForms` in EcoBackend.cpp makes them, at every optimization level.
/// No option describes them, so this number stands for them in the key. Raise it
/// when they change.
inline constexpr unsigned kLazyCallFormsVersion = 1;

/// Appends to `out` one key line for each field of `options` except `verbose`,
/// which does not affect an object. The name of a line is the field's name.
///
/// The result says whether objects lowered with `options` may be cached. It is
/// meant to be false, with nothing appended, if a field asks for an output besides
/// the object, which a cached object could not give. No field does so, and the
/// result is always true.
bool appendObjectLoweringKey(const eco::ObjectLoweringOptions &options, std::string &out);

/// Appends to `out` one key line `codegen.<field>=<value>` for each field of
/// `codegen`, and then the line `lazy-call-forms=<kLazyCallFormsVersion>`.
void appendCodegenKey(const eco::EcoObjectCodegenOptions &codegen, std::string &out);

/// Appends to `out` the key lines of `request`, which is all that `lowerUnitModule`
/// is given apart from the module, the statistics and the cancellation flag.
///
/// The names in `owned` go into one line in member order, because the order affects
/// the object. The fields of `lowering` get the lines of `appendObjectLoweringKey`,
/// with `lowering.` before each name. `feedback` is represented by its digest,
/// which leaves out `FeedbackSite::n` and `FeedbackSite::entries`. The digest of
/// the unit's module, which `eco::run::cache::entryKey` also takes, has to tell
/// those apart. It does so for the evaluator descriptors that eco's lowering makes,
/// whose names determine the entries.
///
/// `bodyPrefix`, `counting`, `loopSwap`, `loopEntry`, `profiling` and `feedback` have
/// a line only when they differ from their defaults. A request that uses none of
/// these therefore has the same lines as if the fields did not exist.
void appendUnitRequestKey(const eco::UnitRequest &request, std::string &out);

} // namespace eco::jit

#endif // ECO_JIT_UNIT_LOWERING_KEY_H
