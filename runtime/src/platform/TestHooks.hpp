//===- TestHooks.hpp - Whether test-only hooks are compiled ---------------===//
//
// Some failures and some internal state cannot be reached from an Elm program, so a test needs help from inside
// the runtime and kernel services to get at them. A release build should not carry that help. This header decides,
// in one place, whether it is compiled, and gives the answer as the macro `ECO_TEST_HOOKS`.
//
// A hook is test-only code placed under `#if ECO_TEST_HOOKS`. Some hooks change what a service does: they make its
// next call fail, for example, replace a function it calls, or give it a made-up event. Others only let a test read
// state.
//
// Some hooks are armed by an environment variable, which also reaches a program that runs in a process of its own.
// Among those variables are `ECO_IOR_FAIL_INIT_FOR_TEST`, described in `IoReactor.cpp`,
// `ECO_WS_CLOSE_TIMEOUT_MS_FOR_TEST`, in `WebSocket.cpp`, and `ECO_TEST_SIGNAL_STORM_HZ`, in `ProgramStart.hpp`.
//
// Not everything made for tests is a hook in this sense. Some members with names ending in `ForTest`, and some
// `ECO_TEST_...` environment variables, do not depend on the macro and are in every build.
//
//===----------------------------------------------------------------------===//

#ifndef ECO_PLATFORM_TEST_HOOKS_HPP
#define ECO_PLATFORM_TEST_HOOKS_HPP

/// Whether test hooks are compiled into this translation unit: 1 if they are, 0 if not.
///
/// A value defined before this header is included, such as one from the command line, is kept. Otherwise the value
/// is 1 when `NDEBUG` is not defined, or when `ECO_HEAP_VALIDATE` is defined as non-zero. As the CMake presets
/// stand, `dev` and `build` are among those that give the runtime and kernel libraries the hooks, and the release
/// presets do not.
///
/// Code that tests the macro must first include this header, directly or through another, because `#if` silently
/// reads an undefined name as 0. With the value 0 a hook is not even declared, so a test must put its uses of one
/// under `#if ECO_TEST_HOOKS` too. Where the declaration has a further condition, such as the platform, the uses
/// must be under that condition as well. The test and the library that defines the hook must be compiled with the same
/// value.
#if !defined(ECO_TEST_HOOKS)
#if !defined(NDEBUG) || (defined(ECO_HEAP_VALIDATE) && ECO_HEAP_VALIDATE)
#define ECO_TEST_HOOKS 1
#else
#define ECO_TEST_HOOKS 0
#endif
#endif

#endif // ECO_PLATFORM_TEST_HOOKS_HPP
