// Turns a graph of tensor operations, given as text, into a graph that Modular MAX can be asked to compile.
//
// MAX is an engine that compiles and runs tensor graphs. It reads a graph as MLIR text in its own `mo` and `rmo`
// dialects. This header is the part of the bridge from eco's `Tensor` to MAX that needs neither the eco heap nor MAX,
// so it can be used and tested without them.
//
// The input is an op list: one node per line, with the last line as the result.
//
//     input <k>          the tensor with index k, counted from 0, among those given to the graph
//     matmul <a> <b>     the matrix product of two rank-2 nodes
//     add <a> <b>        the element-wise sum, with numpy broadcasting
//     sum <a>            the sum of all elements, as a tensor of shape [1]
//
// `<a>` and `<b>` name earlier nodes by their position in the list, counted from 0. Empty lines are skipped and not
// counted.
//
// The work is done in three steps. `parseOps` reads the list into a `Graph`. `infer` gives each node its element type
// (dtype) and shape, and refuses a graph that MAX is not expected to take, or that breaks a rule of eco's eager
// `Tensor` operations, the ones that compute their result at once. `writeMo` writes the checked graph as MLIR. The
// first two steps report a refusal by throwing `Refusal`.
//
// Two kinds of shape must be kept apart, because MAX is assumed not to take inputs of rank 0. The logical shape is the
// one the user of the graph sees, and may be []. The MAX shape is the one written into the MLIR: the logical shape, or
// [1] for rank 0. Both have the same number of elements. Under broadcasting, [1] acts as [] does against any shape of
// rank 1 or more, and [1] with [1] gives [1], the MAX shape of []. A result can therefore be copied out of MAX as it is
// and given its logical shape.
#pragma once

#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

namespace eco::tensormax {

/// The element types of eco tensors, with the numbers that a tensor object in the eco heap stores.
///
/// The numbers repeat the runtime's `TensorDType`, so that this header needs nothing from the runtime. Nothing checks
/// that the two agree. Dtypes are passed as `uint8_t`, so a value that is not listed here can occur.
enum DType : uint8_t { F64 = 0, F32 = 1, I64 = 2, I32 = 3, U8 = 4, Boolean = 5 };

/// The most elements an eco tensor can hold. It repeats the runtime's `kTensorMaxElements`, and nothing checks that the
/// two agree.
constexpr int64_t kMaxElements = 2147483639;
/// The highest rank of an eco tensor. It repeats the runtime's `kTensorMaxRank`, and nothing checks that the two agree.
constexpr size_t kMaxRank = 8;

/// Returns the name of dtype `d` for use in messages, or "?" if `d` is not a `DType`. The string is static.
inline const char *dtypeName(uint8_t d) {
    static const char *names[] = {"F64", "F32", "I64", "I32", "U8", "Boolean"};
    return d <= Boolean ? names[d] : "?";
}

/// Returns the name of dtype `d` as the element type in MAX's `!mo.tensor<[...], T>`, or "?" if `d` is not a `DType`.
/// MAX is assumed to use these names. The string is static.
inline const char *moElementType(uint8_t d) {
    static const char *names[] = {"f64", "f32", "si64", "si32", "ui8", "bool"};
    return d <= Boolean ? names[d] : "?";
}

/// Returns the size in bytes of one element of dtype `d`. A Boolean takes one byte, and so does a `d` that is not a
/// `DType`.
inline uint32_t elemWidth(uint8_t d) { return d == F64 || d == I64 ? 8 : d == F32 || d == I32 ? 4 : 1; }

/// The dimensions of a tensor, outermost first. An empty `Shape` is rank 0, a tensor of one element.
///
/// This is another name for a vector, so nothing stops a dimension from being negative or the rank from exceeding
/// `kMaxRank`.
using Shape = std::vector<int64_t>;

/// Returns the number of elements of a tensor of shape `s`, which is 1 for rank 0. The dimensions are multiplied from
/// the first to the last, and every partial product must fit in an `int64_t`; overflow is not checked.
inline int64_t count(const Shape &s) {
    int64_t n = 1;
    for (int64_t d : s) n *= d;
    return n;
}

/// Returns `s` as text for messages, such as `[2,3]`, or `[]` for rank 0.
inline std::string shapeText(const Shape &s) {
    std::string out = "[";
    for (size_t i = 0; i < s.size(); i++) out += (i ? "," : "") + std::to_string(s[i]);
    return out + "]";
}

/// Returns the MAX shape of the logical shape `s`: `s` itself, or [1] for rank 0.
inline Shape maxShape(const Shape &s) { return s.empty() ? Shape{1} : s; }

/// Computes the shape that `a` and `b` broadcast to by numpy's rule, and returns whether there is one.
///
/// The shapes are aligned at their last dimensions, and a missing dimension counts as 1. Two dimensions fit if they are
/// equal or one of them is 1, and the result has the other one, so 1 against 0 gives 0. The shape is written to `out`,
/// which must not be null and is left unchanged if the shapes do not broadcast. The rule repeats that of `broadcast` in
/// eco's `TensorOps`, so a change to one must be made to the other.
inline bool broadcast(const Shape &a, const Shape &b, Shape *out) {
    const size_t r = a.size() > b.size() ? a.size() : b.size();
    Shape s(r);
    for (size_t k = 0; k < r; k++) {
        const int64_t da = k < a.size() ? a[a.size() - 1 - k] : 1;
        const int64_t db = k < b.size() ? b[b.size() - 1 - k] : 1;
        if (da == db || db == 1) s[r - 1 - k] = da;
        else if (da == 1) s[r - 1 - k] = db;
        else return false;
    }
    *out = s;
    return true;
}

/// What a node of the graph does.
enum class Kind { Input, Matmul, Add, Sum };

/// One node of a graph: an input, or an operation on earlier nodes.
struct Node {
    Kind kind = Kind::Input;
    int a = -1, b = -1; ///< Indices of the operands in `Graph::nodes`; -1 for one the kind does not have.
    int input = -1;     ///< For `Kind::Input`, the index among the tensors given to the graph; otherwise -1.
    // Set by `infer`, and without meaning before it.
    uint8_t dtype = F32;
    Shape shape; ///< The logical shape.
};

/// The operations to run, in an order in which each can be computed from those before it.
///
/// In a graph made by `parseOps`, there is at least one node, each operand that a node's kind takes is the index of an
/// earlier node, and the `input` of each `Kind::Input` node is not negative. `infer` and `writeMo` rely on this without
/// checking it. A node that the result does not use is allowed.
struct Graph {
    std::vector<Node> nodes; ///< The last is the result.
};

/// The exception that reports a malformed op list, or a graph or input that is not supported.
///
/// It is not derived from `std::exception`, so a handler for `std::exception` does not catch it.
struct Refusal {
    std::string message;
};

/// Reads the op list `text`, in the format given at the top of this file.
///
/// The dtypes and shapes of the nodes are not set; `infer` does that. Throws `Refusal` if there is no node, an op is
/// unknown, a number is missing, negative or too large for an `int`, an operand is not an earlier node, or a line has
/// further words. A line that holds only white space is not empty, and is refused as an unknown op. The line number in
/// the message is the node's index, so it does not count empty lines.
inline Graph parseOps(const std::string &text) {
    Graph g;
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line)) {
        if (line.empty()) continue;
        std::istringstream in(line);
        std::string op;
        in >> op;
        Node n;
        const int here = static_cast<int>(g.nodes.size());
        // Reads one operand, which must be the index of an earlier node.
        auto operand = [&](int *slot) {
            if (!(in >> *slot) || *slot < 0 || *slot >= here)
                throw Refusal{"malformed op list at line " + std::to_string(here) + ": '" + line + "'"};
        };
        if (op == "input") {
            n.kind = Kind::Input;
            if (!(in >> n.input) || n.input < 0)
                throw Refusal{"malformed op list at line " + std::to_string(here) + ": '" + line + "'"};
        } else if (op == "matmul" || op == "add") {
            n.kind = op == "matmul" ? Kind::Matmul : Kind::Add;
            operand(&n.a);
            operand(&n.b);
        } else if (op == "sum") {
            n.kind = Kind::Sum;
            operand(&n.a);
        } else {
            throw Refusal{"unknown op '" + op + "' at line " + std::to_string(here)};
        }
        std::string rest;
        if (in >> rest) throw Refusal{"malformed op list at line " + std::to_string(here) + ": '" + line + "'"};
        g.nodes.push_back(n);
    }
    if (g.nodes.empty()) throw Refusal{"empty op list"};
    return g;
}

/// The dtype and logical shape of one tensor given to the graph. The dimensions must not be negative, which `infer`
/// does not check.
struct InputInfo {
    uint8_t dtype;
    Shape shape;
};

/// Returns whether `infer` accepts dtype `d` for an input when its `anyDtype` is false. It accepts F64, F32, I64, I32
/// and U8, for which MAX is assumed to compile all of the operations. Boolean is refused, as it is by the arithmetic of
/// the eager `Tensor` module.
inline bool dtypeSupported(uint8_t d) { return d <= U8; }

/// Sets the dtype and logical shape of each node of `g`, given the tensors that `input` nodes refer to.
///
/// `g` must have the form that `parseOps` gives. Throws `Refusal` if the graph breaks one of these rules:
///
///   - Each tensor that an `input` node names exists in `inputs`, has a dtype that `dtypeSupported` accepts, has a rank
///     of at most `kMaxRank`, and has no dimension of 0.
///   - All tensors that `input` nodes name have the same dtype.
///   - The operands of `matmul` have rank 2, and the columns of the first equal the rows of the second.
///   - The operands of `add` broadcast.
///   - No node has more than `kMaxElements` elements.
///
/// The rule against a dimension of 0 is there because MAX is assumed not to take empty tensors.
///
/// Tensors in `inputs` that no `input` node names are not checked. If `anyDtype` is true, the test of `dtypeSupported`
/// is left out, so that MAX itself can be asked about a dtype. After a refusal, some nodes of `g` may already have been
/// set.
///
/// The dtype of a `sum` is that of its operand, whereas the eager `Tensor.sum` returns a Float.
inline void infer(Graph &g, const std::vector<InputInfo> &inputs, bool anyDtype = false) {
    int firstInput = -1;
    for (size_t i = 0; i < g.nodes.size(); i++) {
        Node &n = g.nodes[i];
        switch (n.kind) {
        case Kind::Input: {
            if (n.input >= static_cast<int>(inputs.size()))
                throw Refusal{"input " + std::to_string(n.input) + " is used, but run was given " +
                              std::to_string(inputs.size()) + " tensor(s)"};
            const InputInfo &in = inputs[n.input];
            if (!anyDtype && !dtypeSupported(in.dtype))
                throw Refusal{std::string("input ") + std::to_string(n.input) + " is a " + dtypeName(in.dtype) +
                              " tensor; MAX graphs take F64, F32, I64, I32 and U8 tensors"};
            if (firstInput >= 0 && inputs[firstInput].dtype != in.dtype)
                throw Refusal{std::string("inputs ") + std::to_string(firstInput) + " and " +
                              std::to_string(n.input) + " have dtypes " + dtypeName(inputs[firstInput].dtype) +
                              " and " + dtypeName(in.dtype) + "; a graph has one dtype"};
            if (firstInput < 0) firstInput = n.input;
            if (in.shape.size() > kMaxRank) throw Refusal{"input of rank above 8"};
            for (int64_t d : in.shape)
                if (d == 0)
                    throw Refusal{"input " + std::to_string(n.input) + " has shape " + shapeText(in.shape) +
                                  "; MAX graphs take no empty tensors"};
            n.dtype = in.dtype;
            n.shape = in.shape;
            break;
        }
        case Kind::Matmul: {
            const Node &a = g.nodes[n.a], &b = g.nodes[n.b];
            if (a.shape.size() != 2 || b.shape.size() != 2 || a.shape[1] != b.shape[0])
                throw Refusal{"matmul: shapes " + shapeText(a.shape) + " and " + shapeText(b.shape) +
                              " do not match"};
            n.dtype = a.dtype;
            n.shape = {a.shape[0], b.shape[1]};
            break;
        }
        case Kind::Add: {
            const Node &a = g.nodes[n.a], &b = g.nodes[n.b];
            if (!broadcast(a.shape, b.shape, &n.shape))
                throw Refusal{"add: shapes " + shapeText(a.shape) + " and " + shapeText(b.shape) +
                              " do not broadcast"};
            n.dtype = a.dtype;
            break;
        }
        case Kind::Sum:
            n.dtype = g.nodes[n.a].dtype;
            n.shape = {1};
            break;
        }
        int64_t c = 1;
        for (int64_t d : n.shape) {
            if (__builtin_mul_overflow(c, d, &c) || c > kMaxElements)
                throw Refusal{"node " + std::to_string(i) + " would have more than " +
                              std::to_string(kMaxElements) + " elements"};
        }
    }
}

/// Returns the arguments of the MAX graph: the indices, among the tensors given to the graph, of those that some
/// `input` node names, even if the result does not depend on that node. Each appears once, in ascending order.
///
/// `writeMo` names the argument at position j of this vector `input<j>`, and MAX must be given its tensor by that name.
/// The number j is therefore not always the k of `input <k>`.
inline std::vector<int> graphArguments(const Graph &g) {
    std::vector<int> args;
    for (const Node &n : g.nodes)
        if (n.kind == Kind::Input) {
            bool seen = false;
            for (int a : args) seen = seen || a == n.input;
            if (!seen) args.push_back(n.input);
        }
    // An insertion sort is enough, because a graph is expected to have few inputs.
    for (size_t i = 1; i < args.size(); i++)
        for (size_t j = i; j > 0 && args[j - 1] > args[j]; j--) std::swap(args[j - 1], args[j]);
    return args;
}

/// Returns MAX's type for a tensor of dtype `dtype` and logical shape `logical`, such as `!mo.tensor<[2, 3], f32>`. The
/// shape written is the MAX shape.
inline std::string moType(uint8_t dtype, const Shape &logical) {
    const Shape s = maxShape(logical);
    std::string out = "!mo.tensor<[";
    for (size_t i = 0; i < s.size(); i++) out += (i ? ", " : "") + std::to_string(s[i]);
    return out + "], " + moElementType(dtype) + ">";
}

/// Returns the graph `g` as the text of an MLIR module that holds one `mo.graph` called `name`.
///
/// `g` must have been through `infer` without a refusal. `name` is written between quotes as it is, so it must not
/// contain a character that MLIR would need escaped. The arguments are those of `graphArguments`, named `input0`,
/// `input1` and so on, and the one result is named `output0`.
///
/// The ops are in MLIR's generic form, and all their data is written as plain attributes and not as MLIR properties, so
/// that `eco::max::verifyModule` also accepts the module after it has been converted to bytecode. Each node other than
/// an input becomes:
///
///   - `matmul`: `rmo.matmul`.
///   - `add`: `rmo.add`, whose operands may differ in shape. MAX is relied on to broadcast them.
///   - `sum`: `rmo.mo.reduce.add` over axis 0. An operand whose MAX shape is not of rank 1 is first flattened by
///     `rmo.reshape`.
inline std::string writeMo(const Graph &g, const std::string &name = "eco_tensor_graph") {
    const std::vector<int> args = graphArguments(g);
    std::vector<std::string> value(g.nodes.size());
    std::ostringstream body;
    int next = 1; // `%0` is the result of `mo.chain.create`, written below.
    // Returns a new SSA value name.
    auto fresh = [&] { return "%" + std::to_string(next++); };
    for (size_t i = 0; i < g.nodes.size(); i++) {
        const Node &n = g.nodes[i];
        const std::string t = moType(n.dtype, n.shape);
        switch (n.kind) {
        case Kind::Input:
            for (size_t j = 0; j < args.size(); j++)
                if (args[j] == n.input) value[i] = "%arg" + std::to_string(j);
            break;
        case Kind::Matmul: {
            const Node &a = g.nodes[n.a], &b = g.nodes[n.b];
            value[i] = fresh();
            body << "    " << value[i] << " = \"rmo.matmul\"(" << value[n.a] << ", " << value[n.b] << ") : ("
                 << moType(a.dtype, a.shape) << ", " << moType(b.dtype, b.shape) << ") -> " << t << "\n";
            break;
        }
        case Kind::Add: {
            const Node &a = g.nodes[n.a], &b = g.nodes[n.b];
            value[i] = fresh();
            body << "    " << value[i] << " = \"rmo.add\"(" << value[n.a] << ", " << value[n.b]
                 << ") {outputParamDecls = #kgen<param.decls[]>} : (" << moType(a.dtype, a.shape) << ", "
                 << moType(b.dtype, b.shape) << ") -> " << t << "\n";
            break;
        }
        case Kind::Sum: {
            const Node &a = g.nodes[n.a];
            std::string in = value[n.a];
            const Shape flat{count(a.shape)};
            if (maxShape(a.shape).size() != 1) {
                const std::string r = fresh();
                body << "    " << r << " = \"rmo.reshape\"(" << in << ") {newShape = #mosh<ape[" << flat[0]
                     << "]> : !mosh.ape} : (" << moType(a.dtype, a.shape) << ") -> " << moType(a.dtype, flat)
                     << "\n";
                in = r;
            }
            value[i] = fresh();
            body << "    " << value[i] << " = \"rmo.mo.reduce.add\"(" << in
                 << ") {axis = 0 : index, outputParamDecls = #kgen<param.decls[]>} : ("
                 << moType(a.dtype, maxShape(a.shape).size() == 1 ? a.shape : flat) << ") -> " << t << "\n";
            break;
        }
        }
    }

    const Node &result = g.nodes.back();
    std::string argTypes, argDecls, argNames;
    for (size_t j = 0; j < args.size(); j++) {
        const Node *in = nullptr;
        for (const Node &n : g.nodes)
            if (n.kind == Kind::Input && n.input == args[j]) in = &n;
        const std::string t = moType(in->dtype, in->shape);
        argTypes += (j ? ", " : "") + t;
        argDecls += (j ? ", " : "") + ("%arg" + std::to_string(j)) + ": " + t;
        argNames += (j ? ", " : "") + ("\"input" + std::to_string(j) + "\"");
    }
    const std::string rt = moType(result.dtype, result.shape);
    const std::string fnType = "(" + argTypes + ") -> " + rt;

    std::ostringstream out;
    out << "\"builtin.module\"() ({\n"
        << "  \"mo.graph\"() ({\n"
        << "  ^bb0(" << argDecls << "):\n"
        << "    %0 = \"mo.chain.create\"() : () -> !mo.chain\n"
        << body.str() << "    \"mo.output\"(" << value.back() << ") {parameters = #kgen<exprs[]>} : (" << rt
        << ") -> ()\n"
        << "  }) {counter = 0 : i64, functionType = " << fnType
        << ", inputParameters = #kgen<param.decls[]>, resultParameters = #kgen<param.decls[]>, signature = "
           "!kgen.generator<"
        << fnType << ">, sym_name = \"" << name << "\", _kernel_library_paths = [], argument_names = ["
        << argNames << "], result_names = [\"output0\"]} : () -> ()\n"
        << "}) {mo.device_info_mapping = {cpu = #M.device_info<\"cpu\", \"cpu\", \"unknown\", \"cpu\">}} : () -> "
           "()\n";
    return out.str();
}

} // namespace eco::tensormax
