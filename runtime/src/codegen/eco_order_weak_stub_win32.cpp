// Lets a Windows binary that calls `Eco_Kernel_Order_register_gc_roots` link when nothing else in it defines that
// function.
//
// The function is elm-kernel's hook for any garbage collector roots of the `Order` values, which need none today, so
// elm-kernel's definition does nothing either. A caller such as `EcoRunner` treats it as optional. Outside Windows
// the caller declares it weak, so the program links without a definition, and calls it only if its address is not
// null. On Windows the caller uses an ordinary declaration, because clang-cl's weak declarations can lead to
// duplicate-symbol errors from lld-link under /WHOLEARCHIVE. An ordinary declaration needs a definition.
//
// This file supplies one as a fallback: a function that does nothing, and an /alternatename directive that tells the
// linker to use it for the hook's name if it finds no other definition. The directive is part of this file's object, so
// it takes effect only in a binary that links that object. There, a caller with an ordinary declaration finds the
// address non-null, so its test of the address passes. On other systems the file is empty.

#if defined(_WIN32)

/// Does nothing. Stands in for `Eco_Kernel_Order_register_gc_roots` when no other definition is linked.
extern "C" void Eco_Kernel_Order_register_gc_roots_default() {}

#pragma comment( \
    linker, \
    "/alternatename:Eco_Kernel_Order_register_gc_roots=Eco_Kernel_Order_register_gc_roots_default")

#endif // _WIN32
