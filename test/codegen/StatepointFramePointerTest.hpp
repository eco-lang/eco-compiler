// The collector's stack walk may leave the frame of a function that contains a statepoint by its frame record, which is
// there only if the function keeps a frame pointer. A statepoint is the form that a call takes in LLVM IR when the
// collector may run during it. `eco::checkStatepointFramePointers` finds a defined function that has one and lacks the
// attribute `"frame-pointer"="all"`, so that emitting the object fails with an error. If the check stopped finding
// them, such an object would be emitted without complaint, and a walk over it could go wrong. These tests call the
// check directly.
//
// The fixtures are small LLVM IR modules, written as text and parsed in memory. In two of them a function `@f` calls
// `@g` through a statepoint, and these differ only in whether `@f` has the attribute `"frame-pointer"="all"`.
//
// What the tests establish:
//
// - With a statepoint and no `frame-pointer` attribute, the check returns an error whose text contains
//   `[gc-fp] function 'f'`.
// - With the same statepoint and `"frame-pointer"="all"`, it returns success.
// - A defined function that makes an ordinary call, and has neither a statepoint nor the attribute, passes.
// - A module that holds only declarations, none with the attribute, passes.
//
// Among what is not tested: other values of the attribute, such as `non-leaf`; a module with several defined functions;
// and that emitting an object runs the check.
#pragma once

#include "../TestSuite.hpp"

/// Adds the four tests of this component to `suite`.
void registerStatepointFramePointerTests(Testing::TestSuite& suite);
