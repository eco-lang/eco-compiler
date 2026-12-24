//===- BrowserExports.cpp - C-linkage exports for Browser module -----------===//
//
// Many of the `Browser` and `Debugger` kernels of elm/browser work on a web page, which a native program does not
// have. A native program that refers to one links only if it has a definition, so this file has definitions even for
// kernels that can do nothing. `KernelExports.h` gives their contracts.
//
// `element`, `document` and `application` return the program record they are given and start nothing, and
// `unsafeCoerce` returns its argument, as it does in JavaScript. The `Browser.Dom` Tasks that can fail are about an
// element with a given id. Natively there is no page to find it in, so they fail with `NotFound id`. The rest have no
// error to give, so they end the process through `unsupportedNatively`.
//
//===----------------------------------------------------------------------===//

#include "../KernelExports.h"
#include "../ExportHelpers.hpp"
#include "../NotSupportedNatively.hpp"
#include "allocator/HeapHelpers.hpp"

using namespace Elm;
using namespace Elm::Kernel;

namespace {

/// Returns a Task that fails with the `Browser.Dom` error `NotFound id`, where `id` is a String. A GC point.
/// The error is constructor 0 with one boxed field, which must match the declaration of `Error` in `Browser.Dom`.
HPtr notFound(HPtr id) {
    HPointer error = alloc::custom(0, {alloc::boxed(Export::decode(id.toBits()))}, 0);
    return Elm_Kernel_Scheduler_fail(HPtr::fromBits(Export::encode(error)));
}

} // anonymous namespace

extern "C" {

HPtr Elm_Kernel_Browser_element(HPtr impl) {
    return impl;
}

HPtr Elm_Kernel_Browser_document(HPtr impl) {
    return impl;
}

HPtr Elm_Kernel_Browser_application(HPtr impl) {
    return impl;
}

HPtr Elm_Kernel_Browser_load(HPtr url) {
    (void)url;
    unsupportedNatively("Browser.Navigation.load");
}

HPtr Elm_Kernel_Browser_reload(HPtr skipCache) {
    (void)skipCache;
    unsupportedNatively("Browser.Navigation.reload");
}

HPtr Elm_Kernel_Browser_pushUrl(HPtr key, HPtr url) {
    (void)key;
    (void)url;
    unsupportedNatively("Browser.Navigation.pushUrl");
}

HPtr Elm_Kernel_Browser_replaceUrl(HPtr key, HPtr url) {
    (void)key;
    (void)url;
    unsupportedNatively("Browser.Navigation.replaceUrl");
}

HPtr Elm_Kernel_Browser_go(HPtr key, int64_t steps) {
    (void)key;
    (void)steps;
    unsupportedNatively("Browser.Navigation.back/forward");
}

HPtr Elm_Kernel_Browser_getViewport() {
    unsupportedNatively("Browser.Dom.getViewport");
}

HPtr Elm_Kernel_Browser_getViewportOf(HPtr id) {
    return notFound(id);
}

HPtr Elm_Kernel_Browser_setViewport(double x, double y) {
    (void)x;
    (void)y;
    unsupportedNatively("Browser.Dom.setViewport");
}

HPtr Elm_Kernel_Browser_setViewportOf(HPtr id, double x, double y) {
    (void)x;
    (void)y;
    return notFound(id);
}

HPtr Elm_Kernel_Browser_getElement(HPtr id) {
    return notFound(id);
}

HPtr Elm_Kernel_Browser_on(HPtr node, HPtr eventName, HPtr handler) {
    (void)node;
    (void)eventName;
    (void)handler;
    unsupportedNatively("Browser.Events.on");
}

HPtr Elm_Kernel_Browser_decodeEvent(HPtr decoder, HPtr event) {
    (void)decoder;
    (void)event;
    unsupportedNatively("Browser.Events.on");
}

HPtr Elm_Kernel_Browser_doc() {
    unsupportedNatively("Browser.Events.on");
}

HPtr Elm_Kernel_Browser_window() {
    unsupportedNatively("Browser.Events.on");
}

HPtr Elm_Kernel_Browser_withWindow(HPtr closure) {
    (void)closure;
    unsupportedNatively("Browser.Dom.getViewport");
}

HPtr Elm_Kernel_Browser_rAF() {
    unsupportedNatively("Browser.Events.onAnimationFrame");
}

HPtr Elm_Kernel_Browser_now() {
    unsupportedNatively("Browser.Events.onAnimationFrame");
}

HPtr Elm_Kernel_Browser_visibilityInfo() {
    unsupportedNatively("Browser.Events.onVisibilityChange");
}

HPtr Elm_Kernel_Browser_call(HPtr functionName, HPtr id) {
    (void)functionName;
    return notFound(id);
}

//===----------------------------------------------------------------------===//
// Debugger Module (elm/browser)
//===----------------------------------------------------------------------===//

HPtr Elm_Kernel_Debugger_init(HPtr value) {
    (void)value;
    unsupportedNatively("The Elm debugger (Debugger.init)");
}

HPtr Elm_Kernel_Debugger_isOpen(HPtr popout) {
    (void)popout;
    unsupportedNatively("The Elm debugger (Debugger.isOpen)");
}

HPtr Elm_Kernel_Debugger_open(HPtr popout) {
    (void)popout;
    unsupportedNatively("The Elm debugger (Debugger.open)");
}

HPtr Elm_Kernel_Debugger_scroll(HPtr popout) {
    (void)popout;
    unsupportedNatively("The Elm debugger (Debugger.scroll)");
}

HPtr Elm_Kernel_Debugger_messageToString(HPtr message) {
    (void)message;
    unsupportedNatively("The Elm debugger (Debugger.messageToString)");
}

HPtr Elm_Kernel_Debugger_download(int64_t historyLength, HPtr json) {
    (void)historyLength;
    (void)json;
    unsupportedNatively("The Elm debugger (Debugger.download)");
}

HPtr Elm_Kernel_Debugger_upload() {
    unsupportedNatively("The Elm debugger (Debugger.upload)");
}

HPtr Elm_Kernel_Debugger_unsafeCoerce(HPtr value) {
    return value;
}

} // extern "C"
