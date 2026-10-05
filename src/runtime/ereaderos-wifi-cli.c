/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "ereaderos-wifi.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void json_string(const char *text)
{
    putchar('"');
    for (const unsigned char *p = (const unsigned char *)text; *p != '\0'; p++) {
        if (*p == '"' || *p == '\\') { putchar('\\'); putchar(*p); }
        else if (*p < 0x20 || *p >= 0x80) printf("\\u%04x", (unsigned)*p);
        else putchar(*p);
    }
    putchar('"');
}

int main(int argc, char **argv)
{
    const char *control = NULL, *runtime = NULL;
    struct ereaderos_wifi_status status = {0};
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--control-socket") == 0 && i + 1 < argc && control == NULL)
            control = argv[++i];
        else if (strcmp(argv[i], "--runtime-parent") == 0 && i + 1 < argc && runtime == NULL)
            runtime = argv[++i];
        else {
            fputs("usage: ereaderos-wifi --control-socket PATH --runtime-parent DIR\n", stderr);
            return 2;
        }
    }
    if (control == NULL || runtime == NULL) {
        fputs("usage: ereaderos-wifi --control-socket PATH --runtime-parent DIR\n", stderr);
        return 2;
    }
    int rc = ereaderos_wifi_status_query(control, runtime, geteuid(), 1200, &status);
    printf("{\"ok\":%s,\"code\":%d,\"errno\":%d,\"state\":",
           rc == 0 ? "true" : "false", status.code, status.system_errno);
    if (status.state_text[0] != '\0') json_string(status.state_text); else fputs("null", stdout);
    fputs(",\"ssid\":", stdout);
    if (status.has_ssid) json_string(status.ssid); else fputs("null", stdout);
    fputs(",\"bssid\":", stdout);
    if (status.has_bssid) json_string(status.bssid); else fputs("null", stdout);
    fputs(",\"ip_address\":", stdout);
    if (status.has_ip_address) json_string(status.ip_address); else fputs("null", stdout);
    fputs("}\n", stdout);
    return rc == 0 ? 0 : 1;
}
