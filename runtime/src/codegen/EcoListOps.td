//===- EcoListOps.td - eco.list operations -----------------*- tablegen -*-===//
//
// The `eco.list.*` ops (plans/eco-span-05-list.md): List templates over chunked lists (HEAP_037-040), and
// the node reads and chunk construction the templates expand into. EcoSpanTemplate expands the template
// ops into loops of the node ops, `eco.span` ops on `ListBacking`s (the `chunk` family) and calls of the
// callback; SpanToLLVM lowers the node ops. Every template op allocates its result (except `foldl`,
// `foldr` and `length`) and is not Pure.
//
// Included from Ops.td.
//
//===----------------------------------------------------------------------===//

//===----------------------------------------------------------------------===//
// Template ops with a callback
//===----------------------------------------------------------------------===//

// A List template op with a callback: the closure, the kernel operands, then the callee's captures. `in_kinds`
// holds the slot kind of each list input's elements, `result_kind` that of the callback's result (for a fold,
// of the accumulator). `callee`, when given, is the function called directly (captures first); otherwise the
// closure is applied.
class Eco_ListCallbackOp<string mnemonic, dag kernelOperands, string summ, list<Trait> traits = []>
    : Eco_Op<mnemonic, traits> {
  let summary = summ;
  let arguments = !con((ins Eco_Value:$callback), kernelOperands,
                       (ins Variadic<Eco_AnyValueOrAggregate>:$captures,
                            DenseI64ArrayAttr:$in_kinds, I64Attr:$result_kind,
                            OptionalAttr<FlatSymbolRefAttr>:$callee));
  let results = (outs Eco_AnyValue:$result);
  let hasVerifier = 1;
}

def Eco_ListMapOp : Eco_ListCallbackOp<"list.map", (ins Eco_Value:$list),
    "List.map as a template: f over the elements first to last (SPAN_014), built forward in chunks">;
def Eco_ListMap2Op : Eco_ListCallbackOp<"list.map2", (ins Eco_Value:$xs, Eco_Value:$ys),
    "List.map2 as a template, to the shorter input">;
def Eco_ListMap3Op : Eco_ListCallbackOp<"list.map3", (ins Eco_Value:$xs, Eco_Value:$ys, Eco_Value:$zs),
    "List.map3 as a template, to the shortest input">;
def Eco_ListMap4Op : Eco_ListCallbackOp<"list.map4",
    (ins Eco_Value:$ws, Eco_Value:$xs, Eco_Value:$ys, Eco_Value:$zs),
    "List.map4 as a template, to the shortest input">;
def Eco_ListMap5Op : Eco_ListCallbackOp<"list.map5",
    (ins Eco_Value:$vs, Eco_Value:$ws, Eco_Value:$xs, Eco_Value:$ys, Eco_Value:$zs),
    "List.map5 as a template, to the shortest input">;
def Eco_ListIndexedMapOp : Eco_ListCallbackOp<"list.indexed_map", (ins Eco_Value:$list),
    "List.indexedMap as a template: f(i, x) with i from 0">;
def Eco_ListFilterOp : Eco_ListCallbackOp<"list.filter", (ins Eco_Value:$list),
    "List.filter as a template: the elements f keeps (f returns a boxed Bool), in order">;
def Eco_ListFoldlOp : Eco_ListCallbackOp<"list.foldl", (ins Eco_AnyValue:$acc, Eco_Value:$list),
    "List.foldl as a template: f over the elements first to last; the result has acc's type">;
def Eco_ListFoldrOp : Eco_ListCallbackOp<"list.foldr", (ins Eco_AnyValue:$acc, Eco_Value:$list),
    "List.foldr as a template: f over the elements last to first; the result has acc's type">;
def Eco_ListAnyOp : Eco_ListCallbackOp<"list.any", (ins Eco_Value:$list),
    "List.any as a template: f over the elements first to last until it returns True; a boxed Bool">;
def Eco_ListAllOp : Eco_ListCallbackOp<"list.all", (ins Eco_Value:$list),
    "List.all as a template: f over the elements first to last until it returns False; a boxed Bool">;
// in_kinds holds the comparator's two parameter kinds, both the element kind.
def Eco_ListSortWithOp : Eco_ListCallbackOp<"list.sort_with", (ins Eco_Value:$list),
    "List.sortWith as a template: a stable merge sort calling the comparator (a -> a -> Order) directly">;

def Eco_ListFilterMapOp : Eco_Op<"list.filter_map"> {
  let summary = "List.filterMap as a template";
  let description = [{
    The payloads of the `Just`s f returns, in order. f returns a `Maybe`, whose representation the compiler
    knows and the template does not (nullable, word-tagged or a heap custom value), so the op carries two
    one-block regions the compiler fills, each taking f's result: `is_just` yields an `i1`, and `payload`
    yields the `Just`'s field, of slot kind `result_kind`. The expander runs `payload` only where `is_just`
    held, so it may project the field without a test. Neither region allocates.
  }];
  let arguments = (ins Eco_Value:$callback, Eco_Value:$list,
                       Variadic<Eco_AnyValueOrAggregate>:$captures,
                       DenseI64ArrayAttr:$in_kinds, I64Attr:$result_kind,
                       OptionalAttr<FlatSymbolRefAttr>:$callee);
  let results = (outs Eco_Value:$result);
  let regions = (region SizedRegion<1>:$is_just, SizedRegion<1>:$payload);
  let hasVerifier = 1;
}

def Eco_ListUnwrapYieldOp : Eco_Op<"list.unwrap_yield", [Terminator, HasParent<"::eco::ListFilterMapOp">]> {
  let summary = "Ends one of eco.list.filter_map's regions with its value";
  let arguments = (ins Eco_AnyValue:$value);
  let assemblyFormat = "$value attr-dict `:` type($value)";
}

//===----------------------------------------------------------------------===//
// Template ops without a callback
//===----------------------------------------------------------------------===//

def Eco_ListLengthOp : Eco_Op<"list.length", [MemoryEffects<[MemRead]>]> {
  let summary = "List.length as a template";
  let description = [{
    The length of `list`: its leading cons cells counted, then the first chunk's `len`, which is the length
    of the rest (HEAP_037). Allocates nothing.
  }];
  let arguments = (ins Eco_Value:$list);
  let results = (outs I64:$length);
  let assemblyFormat = "$list attr-dict `:` type($list)";
}

// A template op that copies elements of slot kind `kind` (the element type's, from the compiler).
class Eco_ListCopyOp<string mnemonic, dag operands, string summ> : Eco_Op<mnemonic> {
  let summary = summ;
  let arguments = !con(operands, (ins I64Attr:$kind));
  let results = (outs Eco_Value:$result);
}

def Eco_ListReverseOp : Eco_ListCopyOp<"list.reverse", (ins Eco_Value:$list),
    "List.reverse as a template, built from the tail in chunks"> {
  let assemblyFormat = "$list prop-dict attr-dict `:` type($list)";
}
def Eco_ListConcatOp : Eco_ListCopyOp<"list.concat", (ins Eco_Value:$lists),
    "List.concat as a template: every inner list but the last non-empty one copied, that one shared"> {
  let assemblyFormat = "$lists prop-dict attr-dict `:` type($lists)";
}
def Eco_ListTakeOp : Eco_ListCopyOp<"list.take", (ins I64:$n, Eco_Value:$list),
    "List.take as a template: the list itself when n reaches its length, else a copy of the first n"> {
  let assemblyFormat = "$n `,` $list prop-dict attr-dict `:` type($list)";
}
def Eco_ListDropOp : Eco_ListCopyOp<"list.drop", (ins I64:$n, Eco_Value:$list),
    "List.drop as a template: a suffix of the input, shared (one chunk view inside a run)"> {
  let assemblyFormat = "$n `,` $list prop-dict attr-dict `:` type($list)";
}

def Eco_ListAppendOp : Eco_Op<"list.append"> {
  let summary = "Concatenate two Lists (a ++ b), typed";
  let description = [{
    Typed replacement for `Elm_Kernel_Utils_append` at `(List _, List _)` mono sites. Accepts every spine
    form (Tag_Cons, Tag_ConsChunk, Nil embedded constant). The result SHARES the rhs spine. With `kind` (the
    element slot kind, set by the compiler when `list.chunks` is on) EcoSpanTemplate expands it as a template
    (plans/eco-span-05): `lhs` copied in chunks, `rhs` the tail. Without it, it lowers to one call of the
    C++ append. Allocates a variable number of objects, so it is deliberately trait-free.
    ```mlir
    %l = eco.list.append %a, %b : !eco.value
    ```
  }];
  let arguments = (ins Eco_Value:$lhs, Eco_Value:$rhs, OptionalAttr<I64Attr>:$kind);
  let results = (outs Eco_Value:$result);
  let assemblyFormat = "$lhs `,` $rhs prop-dict attr-dict `:` type($lhs)";
}

//===----------------------------------------------------------------------===//
// Node reads and chunk construction (emitted by EcoSpanTemplate, lowered by SpanToLLVM)
//===----------------------------------------------------------------------===//

def Eco_ListNodeKindOp : Eco_Op<"list.node_kind", [MemoryEffects<[MemRead]>]> {
  let summary = "What a list node is: 0 Nil, 1 a cons cell, 2 a chunk";
  let arguments = (ins Eco_Value:$node);
  let results = (outs I32:$kind);
  let assemblyFormat = "$node attr-dict `:` type($node)";
}

def Eco_ListConsHeadOp : Eco_Op<"list.cons_head", [MemoryEffects<[MemRead]>]> {
  let summary = "The head of a cons cell, as the result's type (its slot kind)";
  let arguments = (ins Eco_Value:$node);
  let results = (outs Eco_AnyValue:$head);
  let assemblyFormat = "$node attr-dict `:` type($node) `->` type($head)";
}

def Eco_ListConsTailOp : Eco_Op<"list.cons_tail", [MemoryEffects<[MemRead]>]> {
  let summary = "The tail of a cons cell";
  let arguments = (ins Eco_Value:$node);
  let results = (outs Eco_Value:$tail);
  let assemblyFormat = "$node attr-dict `:` type($node)";
}

def Eco_ListChunkOp : Eco_Op<"list.chunk", [MemoryEffects<[MemRead]>]> {
  let summary = "A chunk's fields: its backing, offset, len and next";
  let description = [{
    The fields of a `ConsChunk` (HEAP_037): `backing`, `offset` (the first element's index), `len` (the
    length of the list from here) and `next`. Its run is `[offset, offset + min(len, capacity - offset))`.
  }];
  let arguments = (ins Eco_Value:$node);
  let results = (outs Eco_Value:$backing, I64:$offset, I64:$len, Eco_Value:$next);
  let assemblyFormat = "$node attr-dict `:` type($node)";
}

def Eco_ListMakeChunkOp : Eco_Op<"list.make_chunk", [MemoryEffects<[MemWrite]>]> {
  let summary = "A new chunk view";
  let description = [{
    Allocates a `ConsChunk` (32 bytes, inline) over the finished `backing` from `offset`, with `len` the
    length of the whole list from it and `next` the node after its run; `kind` is the backing's slot kind.
    May collect.
  }];
  let arguments = (ins Eco_Value:$backing, I64:$offset, I64:$len, Eco_Value:$next, I64Attr:$kind);
  let results = (outs Eco_Value:$chunk);
  let assemblyFormat = "$backing `,` $offset `,` $len `,` $next prop-dict attr-dict `:` type($backing)";
}
