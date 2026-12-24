//===- FileExports.cpp - C-linkage exports for File module -----------------===//
//
// elm/file reads files that a user has chosen in a browser, and offers files for download there. A native program has
// no browser to do either, but one that refers to elm/file must still link, so its kernel functions are defined here.
// `KernelExports.h` says what each one does.
//
// By their Elm types, the Tasks that elm/file uses cannot fail, and `File.name` and the like return plain values, so
// neither can report an error to the program. All the functions but one therefore end the program, through
// `unsupportedNatively`, with a message that names the Elm function. `File.decoder` does so too, rather than give a
// decoder that fails. `File.Download.string` and `File.Download.bytes` share a kernel, so their message names both. The
// exception is `makeBytesSafeForInternetExplorer`: in JavaScript it works around a browser defect, and here there is
// nothing to work around.
//
// Two signatures differ from what elm/file expects. `lastModified` is declared to return a raw Int, where the Elm
// function returns a `Time.Posix`, and `downloadUrl` declares two parameters, where elm/file passes only the URL.
// Neither function reads its arguments or returns, so nothing uses the parts that differ.
//
//===----------------------------------------------------------------------===//

#include "../KernelExports.h"
#include "../ExportHelpers.hpp"
#include "../NotSupportedNatively.hpp"

using namespace Elm;
using namespace Elm::Kernel;

extern "C" {

HPtr Elm_Kernel_File_decoder() {
    unsupportedNatively("File.decoder");
}

HPtr Elm_Kernel_File_name(HPtr file) {
    (void)file;
    unsupportedNatively("File.name");
}

HPtr Elm_Kernel_File_mime(HPtr file) {
    (void)file;
    unsupportedNatively("File.mime");
}

int64_t Elm_Kernel_File_size(HPtr file) {
    (void)file;
    unsupportedNatively("File.size");
}

int64_t Elm_Kernel_File_lastModified(HPtr file) {
    (void)file;
    unsupportedNatively("File.lastModified");
}

HPtr Elm_Kernel_File_toString(HPtr file) {
    (void)file;
    unsupportedNatively("File.toString");
}

HPtr Elm_Kernel_File_toBytes(HPtr file) {
    (void)file;
    unsupportedNatively("File.toBytes");
}

HPtr Elm_Kernel_File_toUrl(HPtr file) {
    (void)file;
    unsupportedNatively("File.toUrl");
}

HPtr Elm_Kernel_File_download(HPtr name, HPtr mime, HPtr content) {
    (void)name;
    (void)mime;
    (void)content;
    unsupportedNatively("File.Download.string/bytes");
}

HPtr Elm_Kernel_File_downloadUrl(HPtr name, HPtr url) {
    (void)name;
    (void)url;
    unsupportedNatively("File.Download.url");
}

HPtr Elm_Kernel_File_uploadOne(HPtr mimes) {
    (void)mimes;
    unsupportedNatively("File.Select.file");
}

HPtr Elm_Kernel_File_uploadOneOrMore(HPtr mimes) {
    (void)mimes;
    unsupportedNatively("File.Select.files");
}

HPtr Elm_Kernel_File_makeBytesSafeForInternetExplorer(HPtr bytes) {
    return bytes;
}

} // extern "C"
