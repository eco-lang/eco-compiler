#include "MaxRun.hpp"

#include "MaxLoader.hpp"
#include "MaxVerify.hpp"

#include <unistd.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <new>
#include <unordered_map>

namespace eco::tensormax {
namespace {

namespace fs = std::filesystem;
/// The clock that the times in `RunTimes` are measured with.
using Clock = std::chrono::steady_clock;

/// Returns the milliseconds that have passed since `t0`.
double msSince(Clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

/// Returns MAX's number for the dtype `d`. A `d` that is not a `DType` is taken as Boolean.
M_Dtype maxDtype(uint8_t d) {
    switch (d) {
    case F64: return M_FLOAT64;
    case F32: return M_FLOAT32;
    case I64: return M_INT64;
    case I32: return M_INT32;
    case U8: return M_UINT8;
    default: return M_BOOL;
    }
}

/// A graph compiled by MAX, and the model initialised from it. Until both steps have succeeded, either pointer may be
/// null.
///
/// This is a plain pair of pointers and frees nothing. A model in the process cache is never freed. Any other is freed
/// by the `runText` call that made it, unless an exception ends that call.
struct Model {
    M_AsyncCompiledModel *compiled = nullptr;
    M_AsyncModel *model = nullptr;
};

/// MAX as this process uses it: its functions, one runtime context on the host CPU, and the process cache.
///
/// `engine` makes the only one, and it is never destroyed. If `m` is not null, MAX has made `host` and `context`
/// without reporting an error.
struct Engine {
    const eco::max::Api *m = nullptr;    ///< MAX's functions, or null if MAX cannot be used.
    M_Device *host = nullptr;            ///< The host CPU. May be null if `m` is.
    M_RuntimeContext *context = nullptr; ///< MAX's runtime context on `host`. May be null if `m` is.
    std::string error;                   ///< Why MAX cannot be used, if `m` is null.
    std::unordered_map<std::string, Model> cache; ///< The process cache, by MLIR text. Not guarded by a lock.
};

/// Returns the process's `Engine`, which stays valid until the process exits.
///
/// The first call makes it, loading MAX from `root` and requiring `version` as `eco::max::load` does. Later calls
/// ignore both arguments. If MAX cannot be used, `m` is null and `error` says why, and this is not tried again. If an
/// exception ends the first call, the next one tries again with its own arguments, although `eco::max::load` ignores
/// them if it has already completed an attempt.
Engine &engine(const fs::path &root, const std::string &version) {
    static Engine *e = [&] {
        auto *en = new Engine; // Never deleted, because MAX is never unloaded.
        if (root.empty()) {
            en->error = "MAX is not configured: set ECO_MAX_PACKAGE_ROOT to the `modular` directory of an "
                        "installed max " + version + " wheel";
            return en;
        }
        const eco::max::Api *api = eco::max::load({root, version}, en->error);
        if (!api) return en;
        M_Status *st = api->M_newStatus();
        M_RuntimeConfig *config = api->M_newRuntimeConfig();
        en->host = api->M_newDevice(M_HOST, 0, st);
        if (!api->M_isError(st)) {
            api->M_runtimeConfigAddDevice(config, en->host);
            en->context = api->M_newRuntimeContext(config, st);
        }
        if (api->M_isError(st)) {
            const char *why = api->M_getError(st);
            en->error = std::string("MAX: no runtime context on the host CPU: ") + (why ? why : "");
        } else {
            en->m = api;
        }
        api->M_freeRuntimeConfig(config);
        api->M_freeStatus(st);
        return en;
    }();
    return *e;
}

/// Returns whether `ECO_TENSOR_MAX_NO_PROCESS_CACHE` turns the process cache off, which any value but an empty one and
/// "0" does.
bool processCacheOff() {
    const char *v = std::getenv("ECO_TENSOR_MAX_NO_PROCESS_CACHE");
    return v && *v && std::strcmp(v, "0") != 0;
}

/// A MAX status object, into which MAX's functions report their errors. It is made by the constructor and freed by the
/// destructor.
///
/// A `Status` must not be copied, although nothing prevents it: both copies would free the same status object.
struct Status {
    const eco::max::Api &m; ///< Must outlive this object.
    M_Status *st;           ///< Owned. Passed to the MAX functions whose errors are wanted.
    /// Makes a status object with the functions in `api`, to which a reference is kept.
    explicit Status(const eco::max::Api &api) : m(api), st(api.M_newStatus()) {}
    ~Status() { m.M_freeStatus(st); }
    /// Returns an empty string if no error has been reported, and otherwise `step`, a colon and MAX's message, or a
    /// fixed text in its place if MAX gives none. `step` must not be null.
    std::string error(const char *step) const {
        if (!m.M_isError(st)) return "";
        const char *why = m.M_getError(st);
        return std::string(step) + ": " + (why && *why ? why : "MAX gave no error text");
    }
};

/// A copy of a run of bytes, in memory of its own that is aligned to 64 bytes and freed with the object.
struct AlignedCopy {
    void *p = nullptr; ///< The copy. Not null, even if it holds no bytes.
    /// Copies the `bytes` bytes at `src`, which may be null if `bytes` is 0. Throws `std::bad_alloc` if there is no
    /// memory.
    AlignedCopy(const void *src, size_t bytes) {
        // `std::aligned_alloc` is given a multiple of the alignment, and never 0, which could give a null pointer.
        const size_t size = bytes == 0 ? 64 : (bytes + 63) / 64 * 64;
        p = std::aligned_alloc(64, size);
        if (!p) throw std::bad_alloc();
        if (bytes) std::memcpy(p, src, bytes);
    }
    ~AlignedCopy() { std::free(p); }
    AlignedCopy(const AlignedCopy &) = delete;
    AlignedCopy &operator=(const AlignedCopy &) = delete;
};

/// Returns the size in bytes of the elements of a tensor of dtype `dtype` and shape `s`.
size_t byteSize(uint8_t dtype, const Shape &s) { return static_cast<size_t>(count(s)) * elemWidth(dtype); }

} // namespace

fs::path packageRoot(const char *fallbackRoot) {
    if (const char *v = std::getenv("ECO_MAX_PACKAGE_ROOT"); v && *v) return v;
    return fallbackRoot ? fs::path(fallbackRoot) : fs::path();
}

RunResult runText(const std::string &moText, const std::vector<InputView> &args, uint8_t outDtype,
                  const Shape &outShape, const fs::path &root, const std::string &expectedVersion,
                  bool borrowDirect, const void **outPointer) {
    RunResult r;
    r.dtype = outDtype;
    r.shape = outShape;
    Engine &e = engine(root, expectedVersion);
    if (!e.m) {
        r.status = RunStatus::Unavailable;
        r.message = e.error;
        return r;
    }
    const eco::max::Api &m = *e.m;

    // The inputs are copied before the graph is compiled, which can take long. The views may point into a heap whose
    // objects move, and without `borrowDirect` nothing after this block reads through their `data`.
    std::vector<std::unique_ptr<AlignedCopy>> copies;
    std::vector<void *> pointers;
    {
        const auto c0 = Clock::now();
        for (const InputView &v : args) {
            if (borrowDirect) {
                pointers.push_back(const_cast<void *>(v.data));
            } else {
                copies.push_back(std::make_unique<AlignedCopy>(v.data, byteSize(v.info.dtype, v.info.shape)));
                pointers.push_back(copies.back()->p);
            }
        }
        r.times.copyIn = msSince(c0);
    }

    Model model;
    const bool useCache = !processCacheOff();
    if (auto it = e.cache.find(moText); useCache && it != e.cache.end()) {
        model = it->second;
        r.times.cached = true;
    } else {
        auto t0 = Clock::now();
        static int serial = 0;
        const fs::path dir = fs::temp_directory_path() / ("eco-tensor-max-" + std::to_string(::getpid()));
        std::error_code ec;
        fs::create_directories(dir, ec);
        const fs::path file = dir / ("graph-" + std::to_string(serial++) + ".mlir");
        {
            std::ofstream out(file, std::ios::binary);
            out << moText;
            if (!out) {
                r.status = RunStatus::Failed;
                r.message = "cannot write " + file.string();
                return r;
            }
        }
        const std::string problem = eco::max::verifyModule(file);
        r.times.writeVerify = msSince(t0);
        if (!problem.empty()) {
            fs::remove(file, ec);
            fs::remove(dir, ec);
            r.status = RunStatus::Failed; // Not `Refused`, which is for a fault in an op list.
            r.message = "the generated graph does not pass eco::max::verifyModule: " + problem;
            return r;
        }
        t0 = Clock::now();
        Status st(m);
        M_CompileConfig *config = m.M_newCompileConfig();
        m.M_setModelPath(config, file.c_str());
        model.compiled = m.M_compileModelSync(e.context, &config, st.st);
        std::string err = st.error("compile");
        if (err.empty()) {
            model.model = m.M_initModel(e.context, model.compiled, nullptr, st.st);
            err = st.error("init");
            if (err.empty()) {
                m.M_waitForModel(model.model, st.st);
                err = st.error("init");
            }
        }
        r.times.compile = msSince(t0);
        fs::remove(file, ec);
        fs::remove(dir, ec); // Has no effect while other files are in it.
        if (!err.empty()) {
            if (model.model) m.M_freeModel(model.model);
            if (model.compiled) m.M_freeCompiledModel(model.compiled);
            r.status = RunStatus::Failed;
            r.message = err;
            return r;
        }
        if (useCache) e.cache.emplace(moText, model);
    }

    Clock::time_point t0;
    Status st(m);
    M_AsyncTensorMap *inputs = m.M_newAsyncTensorMap(e.context);
    std::vector<M_TensorSpec *> specs;
    std::string err;
    for (size_t j = 0; j < args.size() && err.empty(); j++) {
        const Shape s = maxShape(args[j].info.shape);
        const std::string name = "input" + std::to_string(j);
        specs.push_back(m.M_newTensorSpec(s.data(), static_cast<int64_t>(s.size()), maxDtype(args[j].info.dtype),
                                          name.c_str(), e.host));
        m.M_borrowTensorInto(inputs, pointers[j], specs.back(), st.st);
        err = st.error(("input" + std::to_string(j)).c_str());
    }
    M_AsyncTensorMap *outputs = nullptr;
    if (err.empty()) {
        t0 = Clock::now();
        outputs = m.M_executeModelSync(e.context, model.model, inputs, st.st);
        r.times.execute = msSince(t0);
        err = st.error("execute");
    }
    if (err.empty() && outputs) {
        M_AsyncTensor *out = m.M_getTensorByNameFrom(outputs, "output0", st.st);
        err = st.error("output0");
        if (err.empty()) {
            t0 = Clock::now();
            const void *data = m.M_getTensorData(out);
            if (outPointer) *outPointer = data;
            const size_t bytes = byteSize(outDtype, outShape);
            r.bytes.resize(bytes);
            if (bytes) std::memcpy(r.bytes.data(), data, bytes);
            r.times.copyOut = msSince(t0);
            m.M_freeTensor(out);
        }
    }
    if (outputs) m.M_freeAsyncTensorMap(outputs);
    m.M_freeAsyncTensorMap(inputs);
    for (M_TensorSpec *s : specs) m.M_freeTensorSpec(s);
    if (!useCache) {
        m.M_freeModel(model.model);
        m.M_freeCompiledModel(model.compiled);
    }
    if (!err.empty()) {
        r.status = RunStatus::Failed;
        r.message = err;
        r.bytes.clear();
        return r;
    }
    r.status = RunStatus::Ok;
    return r;
}

RunResult run(const std::string &ops, const std::vector<InputView> &inputs, const fs::path &root,
              const std::string &expectedVersion) {
    RunResult r;
    std::string text;
    std::vector<InputView> args;
    try {
        Graph g = parseOps(ops);
        std::vector<InputInfo> infos;
        for (const InputView &v : inputs) infos.push_back(v.info);
        infer(g, infos);
        text = writeMo(g);
        for (int k : graphArguments(g)) args.push_back(inputs[k]);
        r.dtype = g.nodes.back().dtype;
        r.shape = g.nodes.back().shape;
    } catch (const Refusal &x) {
        r.status = RunStatus::Refused;
        r.message = x.message;
        return r;
    }
    try {
        return runText(text, args, r.dtype, r.shape, root, expectedVersion);
    } catch (const std::exception &x) {
        r.status = RunStatus::Failed;
        r.message = x.what();
        return r;
    }
}

} // namespace eco::tensormax
