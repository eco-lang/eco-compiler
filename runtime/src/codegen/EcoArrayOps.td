//===- EcoArrayOps.td - eco.array operations ---------------*- tablegen -*-===//
//
// The JsArray callback ops eco.array.map, indexed_map, initialize, foldl and
// foldr (plans/eco-span-03, SPAN_008), expanded by EcoSpanTemplate into span
// loops. There are no array element ops: the JsArray element intrinsics are
// eco.span sequences over the array family (EcoSpanOps.td,
// Compiler.GenerateMlir.ArraySpan).
//
// Included from Ops.td.
//
//===----------------------------------------------------------------------===//

// The JsArray kernels that call back into Elm, as span templates (plans/eco-span-03-jsarray.md, SPAN_008):
// one op per kernel. Code generation emits one in place of a saturated kernel call when `arrayTemplates` is
// on; EcoSpanTemplate expands it into a loop over the array's span that calls `$callback` once per element,
// first to last, except foldr, last to first, whose result depends on the order (callback order is
// not otherwise kept, SPAN_014), and
// fills the result through an array builder.
//
// `$callee`, when present, is the code the callback can only be, from AbiCloning's `callbackStamp`
// (SPAN_006): a lambda's own name or its `$cap` clone, or a specialization's function. It is called directly
// with `$captures` (projected out of the closure once, at emission) and then the arguments. Without it the
// expansion applies `$callback` with a `segmentation_unknown` eco.papExtend, as the kernel applies it through
// `eco_apply_closure_eval`. `elem_kind` and `result_kind` are the slot kinds (0 boxed, 1 Int, 2 Float,
// 3 Char) of the element read and of the callback's result, from the mono types (HEAP_046,
// REP_CLOSURE_003). Not `Pure`: they allocate and run Elm code.
class Eco_ArrayCallbackOp<string mnemonic, dag kernelOperands, string summ>
    : Eco_Op<mnemonic> {
  let summary = summ;
  let arguments = !con((ins Eco_Value:$callback), kernelOperands,
                       (ins Variadic<Eco_AnyValueOrAggregate>:$captures,
                            I64Attr:$elem_kind, I64Attr:$result_kind,
                            OptionalAttr<FlatSymbolRefAttr>:$callee));
  let results = (outs Eco_AnyValue:$result);
  let hasVerifier = 1;
}

def Eco_ArrayMapOp : Eco_ArrayCallbackOp<"array.map", (ins Eco_Value:$array),
    "JsArray.map as a span template: the array of f(a[i])">;
def Eco_ArrayIndexedMapOp : Eco_ArrayCallbackOp<"array.indexed_map",
    (ins I64:$offset, Eco_Value:$array),
    "JsArray.indexedMap as a span template: the array of f(offset + i, a[i])">;
def Eco_ArrayInitializeOp : Eco_ArrayCallbackOp<"array.initialize",
    (ins I64:$size, I64:$offset),
    "JsArray.initialize as a span template: the array of f(offset + i) for i below size">;
def Eco_ArrayFoldlOp : Eco_ArrayCallbackOp<"array.foldl",
    (ins Eco_AnyValue:$acc, Eco_Value:$array),
    "JsArray.foldl as a span template: f over the elements first to last; the result has acc's type">;
def Eco_ArrayFoldrOp : Eco_ArrayCallbackOp<"array.foldr",
    (ins Eco_AnyValue:$acc, Eco_Value:$array),
    "JsArray.foldr as a span template: f over the elements last to first; the result has acc's type">;
