//===- MoGraph.hpp - Tensor.Graph op lists to MAX `mo` graphs (spike) ------===//
//
// The eco 0.3.0 explorations, sub-plan 13 (plans/eco-0.3.0-elm-explorations-13-tensor-max-study.md):
// the part of the Tensor -> MAX bridge that needs neither the eco heap nor MAX.
//
//   - `parseOps` reads the op list `Tensor.Graph.run` serialises (one node per line, operands by line
//     number, the last line the result):
//         input <k>          the k-th tensor given to `run`
//         matmul <a> <b>     rank-2 matrix product (04's `Tensor.matmul` rule)
//         add <a> <b>        element-wise sum with numpy broadcasting (04's `Tensor.add` rule)
//         sum <a>            full reduction; the result has shape [1]
//   - `infer` gives every node its dtype and its *logical* shape (the shape the eager `Tensor` API would
//     give), checking what the eager API checks and what MAX cannot take, and refusing in words.
//   - `writeMo` writes the graph as generic-form MLIR in the form of test/max/graph.mlir: every MAX op
//     with its properties as plain attributes, so eco::max::verifyModule accepts it as text and as
//     bytecode.
//
// MAX refuses rank-0 inputs (plans/nabla-api-in-elm.md), so a rank-0 tensor goes to MAX with shape [1]:
// `maxShape` of a logical shape is the shape itself, or [1] for rank 0. numpy broadcasting gives the same
// result for [1] as for [] against every other shape of rank >= 1, and a result that is rank 0 logically
// is [1] on MAX, with the same single element, so the output is copied out unchanged and given its logical
// shape.
//
// The dtype codes are 02's `TensorDType` (F64 0, F32 1, I64 2, I32 3, U8 4, Boolean 5); this header
// repeats them so that it stands alone (the probe and the unit test link no eco runtime).
//
//===----------------------------------------------------------------------===//
#pragma once

#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

namespace eco::tensormax {

enum DType : uint8_t { F64 = 0, F32 = 1, I64 = 2, I32 = 3, U8 = 4, Boolean = 5 };

/// The most elements an eco tensor holds (HEAP_099, `kTensorMaxElements`).
constexpr int64_t kMaxElements = 2147483639;
/// The highest rank of an eco tensor (HEAP_099, `kTensorMaxRank`).
constexpr size_t kMaxRank = 8;

inline const char *dtypeName(uint8_t d) {
    static const char *names[] = {"F64", "F32", "I64", "I32", "U8", "Boolean"};
    return d <= Boolean ? names[d] : "?";
}

/// MAX's element type name in `!mo.tensor<[...], T>`, as MAX 26.7's graph API prints it.
inline const char *moElementType(uint8_t d) {
    static const char *names[] = {"f64", "f32", "si64", "si32", "ui8", "bool"};
    return d <= Boolean ? names[d] : "?";
}

inline uint32_t elemWidth(uint8_t d) { return d == F64 || d == I64 ? 8 : d == F32 || d == I32 ? 4 : 1; }

using Shape = std::vector<int64_t>;

inline int64_t count(const Shape &s) {
    int64_t n = 1;
    for (int64_t d : s) n *= d;
    return n;
}

inline std::string shapeText(const Shape &s) {
    std::string out = "[";
    for (size_t i = 0; i < s.size(); i++) out += (i ? "," : "") + std::to_string(s[i]);
    return out + "]";
}

/// The shape MAX sees for the logical shape `s`: `s`, or [1] for rank 0.
inline Shape maxShape(const Shape &s) { return s.empty() ? Shape{1} : s; }

/// numpy broadcasting, as `Eco::TensorOps::broadcast`: aligned at the last dimension, each pair equal or one
/// of them 1 (1 against 0 gives 0). False when the shapes do not broadcast.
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

enum class Kind { Input, Matmul, Add, Sum };

struct Node {
    Kind kind = Kind::Input;
    int a = -1, b = -1; // operand node indices (earlier lines)
    int input = -1;     // Kind::Input: the index into run's tensors
    // Filled by `infer`:
    uint8_t dtype = F32;
    Shape shape; // logical
};

struct Graph {
    std::vector<Node> nodes; // in order; the last is the result
};

/// What `run` refuses: the graph or its inputs are outside what the spike (or MAX) supports. Thrown by
/// `parseOps` and `infer`; the kernel turns it into `Err (Refused msg)`.
struct Refusal {
    std::string message;
};

/// Reads the op list `text` (see the file comment). Throws `Refusal` on a malformed list (a defect of
/// Tensor.Graph's serialiser, reported rather than trusted).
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

/// The dtype and shape of one tensor given to `run`.
struct InputInfo {
    uint8_t dtype;
    Shape shape;
};

/// Which dtypes `run` takes. Step 1 of the study probed MAX 26.7's CPU kernels (see plans/tensor-max.md):
/// F64, F32, I64, I32 and U8 compile and run `add`, `matmul` and `sum`. Boolean is refused because 04's
/// `Tensor` gives Boolean tensors no arithmetic, not because of MAX.
inline bool dtypeSupported(uint8_t d) { return d <= U8; }

/// Gives every node its dtype and logical shape; checks the graph against `inputs` with the eager API's rules
/// (and MAX's): one dtype throughout, a supported one; matmul of rank-2 tensors with matching inner
/// dimensions; add of broadcastable shapes; no empty tensor; no result past the element limit. Throws
/// `Refusal` with a message in the style of 04's crashes. `anyDtype` (the step-1 probe only) skips the dtype
/// policy so that MAX itself can be asked about every dtype.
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
        // Every dimension is at most kMaxElements, so a product of two cannot overflow before this check.
        int64_t c = 1;
        for (int64_t d : n.shape) {
            if (__builtin_mul_overflow(c, d, &c) || c > kMaxElements)
                throw Refusal{"node " + std::to_string(i) + " would have more than " +
                              std::to_string(kMaxElements) + " elements"};
        }
    }
}

/// The graph's arguments: the distinct inputs the nodes use, in ascending order of their index into run's
/// tensors. MAX names argument j `input<j>`.
inline std::vector<int> graphArguments(const Graph &g) {
    std::vector<int> args;
    for (const Node &n : g.nodes)
        if (n.kind == Kind::Input) {
            bool seen = false;
            for (int a : args) seen = seen || a == n.input;
            if (!seen) args.push_back(n.input);
        }
    for (size_t i = 1; i < args.size(); i++) // insertion sort: a handful of entries
        for (size_t j = i; j > 0 && args[j - 1] > args[j]; j--) std::swap(args[j - 1], args[j]);
    return args;
}

inline std::string moType(uint8_t dtype, const Shape &logical) {
    const Shape s = maxShape(logical);
    std::string out = "!mo.tensor<[";
    for (size_t i = 0; i < s.size(); i++) out += (i ? ", " : "") + std::to_string(s[i]);
    return out + "], " + moElementType(dtype) + ">";
}

/// The `mo` graph of `g` (already `infer`red) as generic MLIR text, named `name`. Ops, as MAX 26.7's graph
/// API emits them (properties moved into attributes):
///   matmul  "rmo.matmul"(a, b)
///   add     "rmo.add"(a, b) {outputParamDecls = #kgen<param.decls[]>}            (MAX broadcasts itself)
///   sum     "rmo.reshape"(a) {newShape = #mosh<ape[n]> : !mosh.ape}               (only when a is not rank 1)
///           "rmo.mo.reduce.add"(.) {axis = 0 : index, outputParamDecls = #kgen<param.decls[]>}  -> [1]
inline std::string writeMo(const Graph &g, const std::string &name = "eco_tensor_graph") {
    const std::vector<int> args = graphArguments(g);
    std::vector<std::string> value(g.nodes.size());
    std::ostringstream body;
    int next = 1; // %0 is the chain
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
