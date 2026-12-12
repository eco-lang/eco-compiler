// An op outside the supported set is an error naming the op, the function and the profile switch.
// ERROR: eco-jvmc: unsupported op 'eco.tag_word' in @tagged (JVM profile: repr.taggedUnions=false)
"builtin.module"() ({
  "func.func"() <{function_type = (!eco.value) -> (!eco.value), sym_name = "tagged", sym_visibility = "private"}> ({
  ^bb0(%arg0: !eco.value):
    %v1 = "eco.tag_word"(%arg0) {index = 1 : i64} : (!eco.value) -> !eco.value
    "eco.return"(%v1) : (!eco.value) -> ()
  }) : () -> ()
  "func.func"() <{function_type = () -> (!eco.value), sym_name = "main", sym_visibility = "private"}> ({
    %v1 = "eco.constant"() {kind = 2 : i32} : () -> !eco.value
    %v2 = "eco.call"(%v1) {callee = @tagged} : (!eco.value) -> !eco.value
    "eco.return"(%v2) : (!eco.value) -> ()
  }) : () -> ()
  "eco.type_table"() {types = [[0, 0, 0], [1, 0, 1], [2, 0, 2], [3, 0, 3], [4, 0, 4], [5, 0, 5], [6, 1, 0], [7, 2, 2, 0, 2], [8, 3, 2, 2], [9, 4, 0, 3], [10, 4, 3, 2], [11, 1, 4]], fields = [[0, 0], [1, 4], [2, 0], [3, 1], [4, 0]], ctors = [[0, 5, 0, 0], [1, 6, 0, 0], [2, 7, 0, 0], [0, 8, 4, 1], [1, 9, 0, 0]], func_args = [], strings = ["field0", "field1", "x", "y", "field0", "LT", "EQ", "GT", "Just", "Nothing"]} : () -> ()
}) : () -> ()
