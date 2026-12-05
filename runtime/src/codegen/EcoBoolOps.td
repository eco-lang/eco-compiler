//===- EcoBoolOps.td - eco.bool operations -----------------*- tablegen -*-===//
//
// The eco.bool.* ops on i1. Included from Ops.td.
//
//===----------------------------------------------------------------------===//

def Eco_BoolNotOp : Eco_Op<"bool.not", [Pure]> {
  let summary = "Boolean NOT (logical negation)";
  let description = [{
    Logical negation of a boolean value.

    ```mlir
    %result = eco.bool.not %x : i1
    ```
  }];
  let arguments = (ins Eco_Bool:$value);
  let results = (outs Eco_Bool:$result);
  let assemblyFormat = "$value attr-dict `:` type($result)";
}

def Eco_BoolAndOp : Eco_Op<"bool.and", [Pure, Commutative]> {
  let summary = "Boolean AND";
  let description = [{
    Logical AND of two boolean values.

    ```mlir
    %result = eco.bool.and %a, %b : i1
    ```
  }];
  let arguments = (ins Eco_Bool:$lhs, Eco_Bool:$rhs);
  let results = (outs Eco_Bool:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($result)";
}

def Eco_BoolOrOp : Eco_Op<"bool.or", [Pure, Commutative]> {
  let summary = "Boolean OR";
  let description = [{
    Logical OR of two boolean values.

    ```mlir
    %result = eco.bool.or %a, %b : i1
    ```
  }];
  let arguments = (ins Eco_Bool:$lhs, Eco_Bool:$rhs);
  let results = (outs Eco_Bool:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($result)";
}

def Eco_BoolXorOp : Eco_Op<"bool.xor", [Pure, Commutative]> {
  let summary = "Boolean XOR";
  let description = [{
    Logical XOR of two boolean values.

    ```mlir
    %result = eco.bool.xor %a, %b : i1
    ```
  }];
  let arguments = (ins Eco_Bool:$lhs, Eco_Bool:$rhs);
  let results = (outs Eco_Bool:$result);
  let assemblyFormat = "$lhs `,` $rhs attr-dict `:` type($result)";
}
