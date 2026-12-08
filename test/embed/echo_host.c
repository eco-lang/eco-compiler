/* C host for the PortEchoTest program compiled as a shared library.
 *
 * Exercises the Phase 3 embedding API end-to-end:
 *   - pre-start subscribe (placeholder registry entry)
 *   - eco_app_start ready handshake (init effects dispatched before return)
 *   - buffer-until-first-subscribe semantics
 *   - port introspection
 *   - value subscriber -> retain -> eco_port_send_value -> tagger -> update round trip
 *   - cooperative eco_app_stop / eco_app_join
 *
 * Build:
 *   cc echo_host.c -I<eco>/include -L<dir> -l:libecho.so -o echo_host -Wl,-rpath,<dir>
 *   (<eco> is the directory above bin/eco; in the source tree, -I runtime/include)
 *
 * Expected output lines (asserted by the harness):
 *   HOST echoOut: 42
 *   HOST done
 *   HOST ports: echoOut=out echoIn=in
 *   HOST exit: 0
 */

#include <stdio.h>
#include <string.h>

#include <eco/eco_embed.h>

static int got_echo = 0;

static void on_echo_out(const eco_value* payload, void* user) {
    (void)user;
    printf("HOST echoOut: %lld\n", (long long)eco_value_int(payload));
    fflush(stdout);
    got_echo = 1;
    /* Bounce it back into the program (the Elm side logs + finishes): kept, then sent, which takes the reference. */
    eco_port_send_value(eco_port_get("echoIn"), eco_value_retain(payload));
}

int main(int argc, char** argv) {
    /* Subscribe BEFORE start: the program's init command (echoOut 42) must
     * reach us even though it fires during initialization. */
    eco_port_subscribe_value(eco_port_get("echoOut"), on_echo_out, NULL, NULL);

    if (eco_app_start(argc, argv, NULL) != 0) {
        fprintf(stderr, "eco_app_start failed\n");
        return 1;
    }

    /* Ready handshake guarantees registration completed. */
    int in = eco_port_is_incoming("echoIn");
    int out = eco_port_is_incoming("echoOut");
    printf("HOST ports: echoOut=%s echoIn=%s\n",
           out == 0 ? "out" : "BAD",
           in == 1 ? "in" : "BAD");
    fflush(stdout);

    if (!got_echo) {
        fprintf(stderr, "HOST error: init-time echoOut message not seen\n");
        return 1;
    }
    printf("HOST done\n");
    fflush(stdout);

    eco_app_stop();
    int code = eco_app_join();
    printf("HOST exit: %d\n", code);
    return 0;
}
