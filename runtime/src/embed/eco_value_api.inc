// The C functions of the host's value API (eco_embed.h), written once and compiled twice: weak in the runtime
// library (EcoValue.cpp), for programs and test binaries that link the runtime alone, and strong in the embedding
// library (eco_embed.cpp), whose symbols a shared-library link can export while EcoRuntimeStatic's are hidden
// (--exclude-libs), as the port functions are (PortRuntime.cpp, "C ABI"). The includer defines ECO_API_LINKAGE.
//
// Each wrapper converts between the C types and the runtime's (`eco_value` is a `Rep`, `eco_owned_value` a
// `snapshot::Snapshot`) and calls Elm::embedapi.

#ifndef ECO_API_LINKAGE
#error "define ECO_API_LINKAGE before including eco_value_api.inc"
#endif

namespace {
inline const Elm::embedapi::Rep& ecoRep(const eco_value* v) {
    return *reinterpret_cast<const Elm::embedapi::Rep*>(v);
}
inline Elm::embedapi::Rep* ecoRepOut(eco_value* v) { return reinterpret_cast<Elm::embedapi::Rep*>(v); }
inline Elm::snapshot::Snapshot* ecoSnap(const eco_owned_value* o) {
    return reinterpret_cast<Elm::snapshot::Snapshot*>(const_cast<eco_owned_value*>(o));
}
const Elm::embedapi::Rep kEcoNullRep{};
}  // namespace

extern "C" {

// ---- Types ----

ECO_API_LINKAGE uint32_t eco_type_count(void) {
    const Elm::EcoTypeGraph* g = Elm::tg::graph();
    return g ? g->type_count : 0;
}
ECO_API_LINKAGE uint32_t eco_type_generation(void) { return Elm::tg::graphGeneration(); }
ECO_API_LINKAGE int eco_type_kind(eco_type t) { return Elm::embedapi::typeKind(t); }
ECO_API_LINKAGE const char* eco_type_name(eco_type t) { return Elm::tg::valid(t) ? Elm::tg::typeName(t) : nullptr; }
ECO_API_LINKAGE size_t eco_type_print(eco_type t, char* out, size_t cap) {
    const std::string s = Elm::embedapi::typePrint(t);
    if (out && cap) {
        const size_t n = std::min(s.size(), cap - 1);
        std::memcpy(out, s.data(), n);
        out[n] = 0;
    }
    return s.size();
}
ECO_API_LINKAGE eco_type eco_type_lookup(const char* printed) {
    return printed ? Elm::embedapi::typeLookup(printed, std::strlen(printed)) : ECO_TYPE_NONE;
}
ECO_API_LINKAGE eco_type eco_type_lookup_n(const char* printed, size_t n) {
    return Elm::embedapi::typeLookup(printed, n);
}
ECO_API_LINKAGE uint32_t eco_type_arg_count(eco_type t) { return Elm::embedapi::typeArgCount(t); }
ECO_API_LINKAGE eco_type eco_type_arg(eco_type t, uint32_t i) { return Elm::embedapi::typeArg(t, i); }
ECO_API_LINKAGE uint32_t eco_type_field_count(eco_type t) { return Elm::embedapi::typeFieldCount(t); }
ECO_API_LINKAGE const char* eco_type_field_name(eco_type t, uint32_t i) { return Elm::embedapi::typeFieldName(t, i); }
ECO_API_LINKAGE eco_type eco_type_field(eco_type t, uint32_t i) { return Elm::embedapi::typeField(t, i); }
ECO_API_LINKAGE uint32_t eco_type_field_index(eco_type t, const char* name) {
    return Elm::embedapi::typeFieldIndex(t, name, name ? std::strlen(name) : 0);
}
ECO_API_LINKAGE uint32_t eco_type_field_index_n(eco_type t, const char* name, size_t n) {
    return Elm::embedapi::typeFieldIndex(t, name, n);
}
ECO_API_LINKAGE uint32_t eco_type_ctor_count(eco_type t) { return Elm::embedapi::typeCtorCount(t); }
ECO_API_LINKAGE const char* eco_type_ctor_name(eco_type t, uint32_t c) { return Elm::embedapi::typeCtorName(t, c); }
ECO_API_LINKAGE uint32_t eco_type_ctor_arity(eco_type t, uint32_t c) { return Elm::embedapi::typeCtorArity(t, c); }
ECO_API_LINKAGE eco_type eco_type_ctor_arg(eco_type t, uint32_t c, uint32_t i) {
    return Elm::embedapi::typeCtorArg(t, c, i);
}
ECO_API_LINKAGE uint32_t eco_type_ctor_index(eco_type t, const char* name) {
    return Elm::embedapi::ctorIndexByName(t, name);
}
ECO_API_LINKAGE uint32_t eco_type_ctor_index_n(eco_type t, const char* name, size_t n) {
    const std::string s(name ? name : "", name ? n : 0);
    return Elm::embedapi::ctorIndexByName(t, s.c_str());
}

// ---- Reading ----

ECO_API_LINKAGE int eco_value_status(const eco_value* v) {
    return v ? Elm::embedapi::validity(ecoRep(v)) : Elm::embedapi::Expired;
}
ECO_API_LINKAGE int eco_last_value_status(void) { return Elm::embedapi::lastStatus(); }
ECO_API_LINKAGE int eco_in_delivery(void) { return Elm::embedapi::currentDelivery() != 0 ? 1 : 0; }
ECO_API_LINKAGE int eco_callback_payload(eco_value* out) {
    if (!out) return ECO_VALUE_NOT_IN_CALLBACK;
    return Elm::embedapi::callbackPayload(ecoRepOut(out));
}
ECO_API_LINKAGE int eco_value_pin(const eco_value* v, eco_handle* out) {
    if (!v || !out) return ECO_VALUE_NOT_PINNABLE;
    return Elm::embedapi::pin(ecoRep(v), out);
}
ECO_API_LINKAGE int eco_handle_value(eco_handle h, eco_value* out) {
    if (!out) return ECO_VALUE_OUT_OF_RANGE;
    return Elm::embedapi::handleValue(h, ecoRepOut(out));
}
ECO_API_LINKAGE int eco_value_kind(const eco_value* v) { return Elm::embedapi::valueKind(v ? ecoRep(v) : kEcoNullRep); }
ECO_API_LINKAGE int eco_value_json_kind(const eco_value* v) {
    return Elm::embedapi::valueJsonKind(v ? ecoRep(v) : kEcoNullRep);
}
ECO_API_LINKAGE eco_type eco_value_type(const eco_value* v) {
    return Elm::embedapi::valueType(v ? ecoRep(v) : kEcoNullRep);
}
ECO_API_LINKAGE int64_t eco_value_int(const eco_value* v) { return Elm::embedapi::valueInt(v ? ecoRep(v) : kEcoNullRep); }
ECO_API_LINKAGE double eco_value_float(const eco_value* v) {
    return Elm::embedapi::valueFloat(v ? ecoRep(v) : kEcoNullRep);
}
ECO_API_LINKAGE uint32_t eco_value_char(const eco_value* v) {
    return Elm::embedapi::valueChar(v ? ecoRep(v) : kEcoNullRep);
}
ECO_API_LINKAGE int eco_value_bool(const eco_value* v) { return Elm::embedapi::valueBool(v ? ecoRep(v) : kEcoNullRep); }
ECO_API_LINKAGE size_t eco_value_string_utf8(const eco_value* v, char* out, size_t cap) {
    return Elm::embedapi::valueStringUtf8(v ? ecoRep(v) : kEcoNullRep, out, cap);
}
ECO_API_LINKAGE size_t eco_value_string_length(const eco_value* v) {
    return Elm::embedapi::valueStringLength(v ? ecoRep(v) : kEcoNullRep);
}
ECO_API_LINKAGE int eco_value_string_segments(const eco_value* v, eco_segment_fn seg, void* user) {
    if (!seg) return Elm::embedapi::WrongKind;
    return Elm::embedapi::valueStringSegments(v ? ecoRep(v) : kEcoNullRep, seg, user);
}
ECO_API_LINKAGE void eco_value_bytes(const eco_value* v, const uint8_t** data, size_t* len) {
    const uint8_t* d = nullptr;
    size_t n = 0;
    Elm::embedapi::valueBytes(v ? ecoRep(v) : kEcoNullRep, &d, &n);
    if (data) *data = d;
    if (len) *len = n;
}
ECO_API_LINKAGE uint32_t eco_value_count(const eco_value* v) {
    return Elm::embedapi::valueCount(v ? ecoRep(v) : kEcoNullRep);
}
ECO_API_LINKAGE int eco_value_at(const eco_value* v, uint32_t i, eco_value* out) {
    if (!out) return Elm::embedapi::OutOfRange;
    return Elm::embedapi::valueAt(v ? ecoRep(v) : kEcoNullRep, i, *ecoRepOut(out));
}
ECO_API_LINKAGE int eco_value_field(const eco_value* v, const char* name, eco_value* out) {
    if (!out) return Elm::embedapi::NoSuchField;
    return Elm::embedapi::valueField(v ? ecoRep(v) : kEcoNullRep, name, name ? std::strlen(name) : 0,
                                     *ecoRepOut(out));
}
ECO_API_LINKAGE int eco_value_field_n(const eco_value* v, const char* name, size_t n, eco_value* out) {
    if (!out) return Elm::embedapi::NoSuchField;
    return Elm::embedapi::valueField(v ? ecoRep(v) : kEcoNullRep, name, n, *ecoRepOut(out));
}
ECO_API_LINKAGE const char* eco_value_ctor_name(const eco_value* v) {
    return Elm::embedapi::valueCtorName(v ? ecoRep(v) : kEcoNullRep);
}
ECO_API_LINKAGE uint32_t eco_value_ctor_index(const eco_value* v) {
    return Elm::embedapi::valueCtorIndex(v ? ecoRep(v) : kEcoNullRep);
}
ECO_API_LINKAGE int eco_value_just(const eco_value* v, eco_value* out) {
    if (!out) return Elm::embedapi::WrongKind;
    return Elm::embedapi::valueJust(v ? ecoRep(v) : kEcoNullRep, *ecoRepOut(out));
}
ECO_API_LINKAGE int eco_value_dynamic(const eco_value* v, eco_value* payload) {
    if (!payload) return Elm::embedapi::WrongKind;
    return Elm::embedapi::valueDynamic(v ? ecoRep(v) : kEcoNullRep, *ecoRepOut(payload));
}
ECO_API_LINKAGE eco_iter* eco_iter_new(const eco_value* v) { return Elm::embedapi::iterNew(v ? ecoRep(v) : kEcoNullRep); }
ECO_API_LINKAGE int eco_iter_next(eco_iter* it, eco_value* elem_or_key, eco_value* val) {
    return Elm::embedapi::iterNext(it, elem_or_key ? ecoRepOut(elem_or_key) : nullptr, val ? ecoRepOut(val) : nullptr);
}
ECO_API_LINKAGE void eco_iter_free(eco_iter* it) { Elm::embedapi::iterFree(it); }

ECO_API_LINKAGE eco_owned_value* eco_value_retain(const eco_value* v) {
    return Elm::embedapi::retain(v ? ecoRep(v) : kEcoNullRep);
}
ECO_API_LINKAGE void eco_value_ref(eco_owned_value* o) {
    if (o) Elm::snapshot::ref(ecoSnap(o));
}
ECO_API_LINKAGE void eco_value_unref(eco_owned_value* o) {
    if (o) Elm::snapshot::unref(ecoSnap(o));
}
ECO_API_LINKAGE void eco_value_root(const eco_owned_value* o, eco_value* out) {
    if (!out) return;
    *ecoRepOut(out) = o ? Elm::embedapi::rootOf(ecoSnap(o)) : Elm::embedapi::Rep{};
}


// ---- Building ----

ECO_API_LINKAGE eco_builder* eco_builder_new(eco_type t) { return Elm::embedapi::builderNew(t); }
ECO_API_LINKAGE int eco_builder_status(const eco_builder* b) { return Elm::embedapi::builderStatus(b); }
ECO_API_LINKAGE const char* eco_builder_error(const eco_builder* b) { return Elm::embedapi::builderError(b); }
ECO_API_LINKAGE int eco_last_build_status(void) { return Elm::embedapi::lastBuildStatus(); }
#define ECO_B(b) if (!(b)) return ECO_BUILD_TYPE
ECO_API_LINKAGE int eco_put_int(eco_builder* b, int64_t v) { ECO_B(b); return Elm::embedapi::putInt(b, v); }
ECO_API_LINKAGE int eco_put_float(eco_builder* b, double v) { ECO_B(b); return Elm::embedapi::putFloat(b, v); }
ECO_API_LINKAGE int eco_put_char(eco_builder* b, uint32_t c) { ECO_B(b); return Elm::embedapi::putChar(b, c); }
ECO_API_LINKAGE int eco_put_bool(eco_builder* b, int v) { ECO_B(b); return Elm::embedapi::putBool(b, v); }
ECO_API_LINKAGE int eco_put_unit(eco_builder* b) { ECO_B(b); return Elm::embedapi::putUnit(b); }
ECO_API_LINKAGE int eco_put_string_utf8(eco_builder* b, const char* s, size_t n) {
    ECO_B(b);
    return Elm::embedapi::putStringUtf8(b, s, n);
}
ECO_API_LINKAGE int eco_put_string_utf16(eco_builder* b, const uint16_t* u, size_t n) {
    ECO_B(b);
    return Elm::embedapi::putStringUtf16(b, u, n);
}
ECO_API_LINKAGE int eco_put_bytes(eco_builder* b, const uint8_t* d, size_t n) {
    ECO_B(b);
    return Elm::embedapi::putBytes(b, d, n);
}
ECO_API_LINKAGE int eco_put_bytes_lent(eco_builder* b, const uint8_t* d, size_t n, eco_port_release release,
                                       void* ctx) {
    ECO_B(b);
    return Elm::embedapi::putBytesLent(b, d, n, release, ctx);
}
ECO_API_LINKAGE int eco_put_string_utf16_lent(eco_builder* b, const uint16_t* u, size_t n, eco_port_release release,
                                              void* ctx) {
    ECO_B(b);
    return Elm::embedapi::putStringUtf16Lent(b, u, n, release, ctx);
}
ECO_API_LINKAGE int eco_put_bytes_fill(eco_builder* b, size_t cap, eco_bytes_fill fill, void* user) {
    ECO_B(b);
    return Elm::embedapi::putBytesFill(b, cap, fill, user);
}
ECO_API_LINKAGE int eco_put_bytes_fill_from(eco_builder* b, const eco_value* src, size_t cap, eco_bytes_fill_from fill,
                                            void* user) {
    ECO_B(b);
    return Elm::embedapi::putBytesFillFrom(b, src ? ecoRep(src) : kEcoNullRep, cap, fill, user);
}
ECO_API_LINKAGE int eco_put_ctor(eco_builder* b, const char* name) {
    ECO_B(b);
    return Elm::embedapi::putCtor(b, name, name ? std::strlen(name) : 0);
}
ECO_API_LINKAGE int eco_put_ctor_n(eco_builder* b, const char* name, size_t n) {
    ECO_B(b);
    return Elm::embedapi::putCtor(b, name, n);
}
ECO_API_LINKAGE int eco_put_value(eco_builder* b, const eco_value* v) {
    ECO_B(b);
    return Elm::embedapi::putValue(b, v ? ecoRep(v) : kEcoNullRep);
}
ECO_API_LINKAGE int eco_begin_list(eco_builder* b) { ECO_B(b); return Elm::embedapi::beginList(b); }
ECO_API_LINKAGE int eco_begin_array(eco_builder* b) { ECO_B(b); return Elm::embedapi::beginArray(b); }
ECO_API_LINKAGE int eco_begin_tuple(eco_builder* b) { ECO_B(b); return Elm::embedapi::beginTuple(b); }
ECO_API_LINKAGE int eco_begin_record(eco_builder* b) { ECO_B(b); return Elm::embedapi::beginRecord(b); }
ECO_API_LINKAGE int eco_field(eco_builder* b, const char* name) {
    ECO_B(b);
    return Elm::embedapi::field(b, name, name ? std::strlen(name) : 0);
}
ECO_API_LINKAGE int eco_field_n(eco_builder* b, const char* name, size_t n) {
    ECO_B(b);
    return Elm::embedapi::field(b, name, n);
}
ECO_API_LINKAGE int eco_begin_ctor(eco_builder* b, const char* name) {
    ECO_B(b);
    return Elm::embedapi::beginCtor(b, name, name ? std::strlen(name) : 0);
}
ECO_API_LINKAGE int eco_begin_ctor_n(eco_builder* b, const char* name, size_t n) {
    ECO_B(b);
    return Elm::embedapi::beginCtor(b, name, n);
}
ECO_API_LINKAGE int eco_begin_ctor_index(eco_builder* b, uint32_t i) { ECO_B(b); return Elm::embedapi::beginCtorIndex(b, i); }
ECO_API_LINKAGE int eco_put_nothing(eco_builder* b) { ECO_B(b); return Elm::embedapi::putNothing(b); }
ECO_API_LINKAGE int eco_begin_just(eco_builder* b) { ECO_B(b); return Elm::embedapi::beginJust(b); }
ECO_API_LINKAGE int eco_begin_dict(eco_builder* b) { ECO_B(b); return Elm::embedapi::beginDict(b); }
ECO_API_LINKAGE int eco_begin_set(eco_builder* b) { ECO_B(b); return Elm::embedapi::beginSet(b); }
ECO_API_LINKAGE int eco_begin_dynamic(eco_builder* b, eco_type inner) {
    ECO_B(b);
    return Elm::embedapi::beginDynamic(b, inner);
}
ECO_API_LINKAGE int eco_json_null(eco_builder* b) { ECO_B(b); return Elm::embedapi::jsonNull(b); }
ECO_API_LINKAGE int eco_json_bool(eco_builder* b, int v) { ECO_B(b); return Elm::embedapi::jsonBool(b, v); }
ECO_API_LINKAGE int eco_json_int(eco_builder* b, int64_t v) { ECO_B(b); return Elm::embedapi::jsonInt(b, v); }
ECO_API_LINKAGE int eco_json_float(eco_builder* b, double v) { ECO_B(b); return Elm::embedapi::jsonFloat(b, v); }
ECO_API_LINKAGE int eco_json_string_utf8(eco_builder* b, const char* s, size_t n) {
    ECO_B(b);
    return Elm::embedapi::jsonStringUtf8(b, s, n);
}
ECO_API_LINKAGE int eco_json_string_utf16(eco_builder* b, const uint16_t* u, size_t n) {
    ECO_B(b);
    return Elm::embedapi::jsonStringUtf16(b, u, n);
}
ECO_API_LINKAGE int eco_json_begin_array(eco_builder* b) { ECO_B(b); return Elm::embedapi::jsonBeginArray(b); }
ECO_API_LINKAGE int eco_json_begin_object(eco_builder* b) { ECO_B(b); return Elm::embedapi::jsonBeginObject(b); }
ECO_API_LINKAGE int eco_json_key_utf8(eco_builder* b, const char* s, size_t n) {
    ECO_B(b);
    return Elm::embedapi::jsonKeyUtf8(b, s, n);
}
ECO_API_LINKAGE int eco_json_key_utf16(eco_builder* b, const uint16_t* u, size_t n) {
    ECO_B(b);
    return Elm::embedapi::jsonKeyUtf16(b, u, n);
}
ECO_API_LINKAGE int eco_end(eco_builder* b) { ECO_B(b); return Elm::embedapi::end(b); }
#undef ECO_B
ECO_API_LINKAGE eco_owned_value* eco_builder_finish(eco_builder* b) { return Elm::embedapi::builderFinish(b); }
ECO_API_LINKAGE void eco_builder_free(eco_builder* b) { Elm::embedapi::builderFree(b); }

}  // extern "C"
