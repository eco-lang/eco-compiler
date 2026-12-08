/* Compiles <eco/eco_embed.h> alone, as C99 with warnings as errors, to show it is self-contained
 * (plans/native-bytes-ports-2.md §4 step 9, plans/native-port-values.md). Built by the embed-header-c target; never
 * linked. */
#include <eco/eco_embed.h>

int eco_header_check_c(void) {
    int (*lentBytes)(eco_builder*, const uint8_t*, size_t, eco_port_release, void*) = eco_put_bytes_lent;
    int (*lentText)(eco_builder*, const uint16_t*, size_t, eco_port_release, void*) = eco_put_string_utf16_lent;
    return ECO_PORT_IN + ECO_EMIT_QUEUED + ECO_BUILD_OK + (int)sizeof(eco_bytes_fill) + (int)sizeof(eco_value) +
           (int)sizeof(eco_value_callback) + (lentBytes != 0) + (lentText != 0);
}
