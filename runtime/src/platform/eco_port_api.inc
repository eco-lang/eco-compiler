// The port C functions of the host API (eco_embed.h), written once and compiled twice, as eco_value_api.inc is: weak
// in the runtime library (PortRuntime.cpp) and strong in the embedding library (eco_embed.cpp). The includer
// defines ECO_API_LINKAGE.

#ifndef ECO_API_LINKAGE
#error "define ECO_API_LINKAGE before including eco_port_api.inc"
#endif

namespace {
inline int ecoSendCode(Elm::Platform::PortRuntime::SendResult r) {
    switch (r) {
        case Elm::Platform::PortRuntime::SendResult::Queued: return 0;
        case Elm::Platform::PortRuntime::SendResult::Rejected: return 2;
        default: return 1;
    }
}
}  // namespace

extern "C" {

ECO_API_LINKAGE const char* eco_last_error(void) { return Elm::Platform::PortRuntime::lastError().c_str(); }

ECO_API_LINKAGE int eco_port_count(void) { return Elm::Platform::PortRuntime::instance().portCount(); }

ECO_API_LINKAGE const char* eco_port_name(int i) { return Elm::Platform::PortRuntime::instance().portName(i); }

ECO_API_LINKAGE int eco_port_is_incoming(const char* port) {
    return Elm::Platform::PortRuntime::instance().isIncoming(port);
}

ECO_API_LINKAGE eco_port* eco_port_get(const char* name) { return Elm::Platform::PortRuntime::instance().get(name); }

ECO_API_LINKAGE int eco_port_kind(const eco_port* port) { return Elm::Platform::PortRuntime::kindOf(port); }

ECO_API_LINKAGE const char* eco_port_get_name(const eco_port* port) { return port ? port->name.c_str() : nullptr; }

ECO_API_LINKAGE uint32_t eco_port_type(const eco_port* port) { return Elm::Platform::PortRuntime::typeOf(port); }

ECO_API_LINKAGE int eco_port_subscribe_value(eco_port* port, Elm::Platform::EcoValueCallback cb, void* user,
                                             Elm::Platform::EcoDestroyFn destroy) {
    return Elm::Platform::PortRuntime::instance().subscribe(port, cb, user, destroy) ? 0 : 1;
}

ECO_API_LINKAGE int eco_port_unsubscribe_value(eco_port* port, Elm::Platform::EcoValueCallback cb, void* user) {
    return Elm::Platform::PortRuntime::instance().unsubscribe(port, cb, user) ? 0 : 1;
}

ECO_API_LINKAGE int eco_port_send_value(eco_port* port, eco_owned_value* value) {
    return ecoSendCode(Elm::Platform::PortRuntime::instance().sendValue(
        port, reinterpret_cast<Elm::snapshot::Snapshot*>(value)));
}

ECO_API_LINKAGE int eco_port_send_builder(eco_port* port, eco_builder* b) {
    return ecoSendCode(Elm::Platform::PortRuntime::instance().sendBuilder(port, b));
}

ECO_API_LINKAGE int eco_port_send_buffer(eco_port* port, const uint8_t* data, size_t length,
                                         Elm::Platform::EcoPortRelease release, void* ctx) {
    return Elm::Platform::PortRuntime::instance().sendBuffer(port, data, length, release, ctx) ? 0 : 1;
}

ECO_API_LINKAGE int eco_port_emit(eco_port* port, size_t capacity, Elm::Platform::EcoBytesFill fill, void* user) {
    return Elm::Platform::PortRuntime::instance().emit(port, capacity, fill, user);
}

ECO_API_LINKAGE eco_builder* eco_builder_new_direct(const eco_port* port) {
    return Elm::embedapi::builderNewDirect(const_cast<eco_port*>(port), Elm::Platform::PortRuntime::typeOf(port),
                                           Elm::Platform::PortRuntime::kindOf(port) == Elm::Platform::kPortIn);
}

ECO_API_LINKAGE eco_builder* eco_builder_for_port(const eco_port* port) {
    if (Elm::Platform::PortRuntime::kindOf(port) != Elm::Platform::kPortIn)
        return Elm::embedapi::builderNewRefused(ECO_BUILD_NOT_A_PORT, "not a registered incoming port");
    return Elm::embedapi::builderNew(Elm::Platform::PortRuntime::typeOf(port));
}

}  // extern "C"
