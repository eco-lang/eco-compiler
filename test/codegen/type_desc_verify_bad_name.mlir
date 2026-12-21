// RUN: not %ecoc %s -emit=mlir 2>&1 | %FileCheck %s
//
// CGEN_109: a descriptor's symbol is the name of its key, `__eco_type_<13 hex of A>_<13 hex of B>`, so a type's
// name is a function of the type alone. See type_desc_verify.mlir for the valid forms.
//
// CHECK: error: 'eco.type_desc' op symbol must be '@__eco_type_000000000000a_0000000000001', the name of its key

module {
  eco.type_desc @__eco_type_0000000000010_0000000000001 <{key = array<i64: 10, 1>, shape = 1 : i64, kind = 0 : i32, prim = 0 : i32}>
}
