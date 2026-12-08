/* C host for the elm-actor-kafka worker example — the native equivalent of
 * its Node index.ts:
 *   - logPort messages -> stdout
 *   - notifyP2PSend -> bounced back into onP2PSend (port-bounce delivery)
 *   - runs ~3 seconds, then stops
 *
 * Build:
 *   cc kafka_host.c -I<eco>/include -L<dir> -l:libkafka.so -o kafka_host -Wl,-rpath,<dir>
 *   (<eco> is the directory above bin/eco; in the source tree, -I runtime/include)
 */

#include <stdio.h>
#include <unistd.h>

#include <eco/eco_embed.h>

static void on_log(const eco_value* payload, void* user) {
    char text[1024];
    (void)user;
    if (eco_value_kind(payload) == ECO_STRING) {
        eco_value_string_utf8(payload, text, sizeof text);
        printf("LOG %s\n", text);
    } else {
        eco_type_print(eco_value_type(payload), text, sizeof text);
        printf("LOG <a %s>\n", text);
    }
    fflush(stdout);
}

static void on_notify(const eco_value* payload, void* user) {
    (void)user;
    /* Echo notifyP2PSend back through onP2PSend (port-bounce): kept, then sent, which takes the reference. */
    eco_port_send_value(eco_port_get("onP2PSend"), eco_value_retain(payload));
}

int main(int argc, char** argv) {
    eco_port_subscribe_value(eco_port_get("logPort"), on_log, NULL, NULL);
    eco_port_subscribe_value(eco_port_get("notifyP2PSend"), on_notify, NULL, NULL);

    if (eco_app_start(argc, argv, NULL) != 0) {
        fprintf(stderr, "eco_app_start failed\n");
        return 1;
    }

    printf("HOST started; %d ports registered\n", eco_port_count());
    fflush(stdout);

    sleep(3);

    printf("HOST stopping\n");
    fflush(stdout);
    eco_app_stop();
    return eco_app_join() == 0 ? 0 : 1;
}
