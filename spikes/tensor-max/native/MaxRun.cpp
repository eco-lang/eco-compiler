//===- MaxRun.cpp - compile and run a MoGraph on MAX (spike) ---------------===//
// See MaxRun.hpp.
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
using Clock = std::chrono::steady_clock;

double msSince(Clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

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

struct Model {
    M_AsyncCompiledModel *compiled = nullptr;
    M_AsyncModel *model = nullptr;
};

/// MAX loaded once per process, one runtime context on the host CPU, and the compiled-model cache.
struct Engine {
    const eco::max::Api *m = nullptr;
    M_Device *host = nullptr;
    M_RuntimeContext *context = nullptr;
    std::string error; // why MAX is unavailable, when m is null
    std::unordered_map<std::string, Model> cache;
};

Engine &engine(const fs::path &root, const std::string &version) {
    static Engine *e = [&] {
        auto *en = new Engine; // lives as long as the process: MAX is never unloaded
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

bool processCacheOff() {
    const char *v = std::getenv("ECO_TENSOR_MAX_NO_PROCESS_CACHE");
    return v && *v && std::strcmp(v, "0") != 0;
}

/// The status of a MAX call: an error string, or "" when it succeeded.
struct Status {
    const eco::max::Api &m;
    M_Status *st;
    explicit Status(const eco::max::Api &api) : m(api), st(api.M_newStatus()) {}
    ~Status() { m.M_freeStatus(st); }
    std::string error(const char *step) const {
        if (!m.M_isError(st)) return "";
        const char *why = m.M_getError(st);
        return std::string(step) + ": " + (why && *why ? why : "MAX gave no error text");
    }
};

/// A 64-byte aligned copy of `bytes` bytes at `src` (at least 64 bytes allocated, so a 0-byte tensor still has
/// a valid pointer).
struct AlignedCopy {
    void *p = nullptr;
    AlignedCopy(const void *src, size_t bytes) {
        const size_t size = bytes == 0 ? 64 : (bytes + 63) / 64 * 64;
        p = std::aligned_alloc(64, size);
        if (!p) throw std::bad_alloc();
        if (bytes) std::memcpy(p, src, bytes);
    }
    ~AlignedCopy() { std::free(p); }
    AlignedCopy(const AlignedCopy &) = delete;
    AlignedCopy &operator=(const AlignedCopy &) = delete;
};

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

    // Copy the inputs first (or, for the probe only, borrow the callers' memory): the callers' views may point
    // into the Elm heap, and nothing after this line reads them, so the (long) compile below cannot see a
    // moved or collected tensor whatever the heap does meanwhile.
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

    // Compile, or take the model from the process cache.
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
            r.status = RunStatus::Failed; // a defect of the writer, not of the user's graph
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
        fs::remove(dir, ec); // only when empty
        if (!err.empty()) {
            if (model.model) m.M_freeModel(model.model);
            if (model.compiled) m.M_freeCompiledModel(model.compiled);
            r.status = RunStatus::Failed;
            r.message = err;
            return r;
        }
        if (useCache) e.cache.emplace(moText, model);
    }

    // Run on the copies made above, and copy the output out.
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
