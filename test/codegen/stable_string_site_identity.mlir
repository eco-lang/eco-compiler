// RUN: %ecoc %s -emit=jit 2>&1 | %FileCheck %s
// RUN: env ECO_STRLIT_CACHE=0 %ecoc %s -emit=jit 2>&1 | %FileCheck %s
//
// Runtime literal interning is per data address, not by content. A repeated
// evaluation of one site must reuse its heap string, while another equal-content
// site must retain its distinct heap string, with the mutable slot cache on/off.
// Pointer comparisons stay pointer comparisons, without crossing a slot ABI.

module {
  func.func @one_site() -> !eco.value {
    %s = eco.string_literal "same-content" : !eco.value
    return %s : !eco.value
  }

  func.func @main() -> i64 {
    %a = func.call @one_site() : () -> !eco.value
    %b = func.call @one_site() : () -> !eco.value
    %c = eco.string_literal "same-content" : !eco.value
    %ap = builtin.unrealized_conversion_cast %a : !eco.value to !llvm.ptr<1>
    %bp = builtin.unrealized_conversion_cast %b : !eco.value to !llvm.ptr<1>
    %cp = builtin.unrealized_conversion_cast %c : !eco.value to !llvm.ptr<1>
    %same = llvm.icmp "eq" %ap, %bp : !llvm.ptr<1>
    %distinct = llvm.icmp "ne" %ap, %cp : !llvm.ptr<1>
    %same64 = arith.extui %same : i1 to i64
    %distinct64 = arith.extui %distinct : i1 to i64
    eco.dbg %same64 : i64
    eco.dbg %distinct64 : i64
    %zero = arith.constant 0 : i64
    return %zero : i64
  }
}

// CHECK: [eco.dbg] 1
// CHECK: [eco.dbg] 1
