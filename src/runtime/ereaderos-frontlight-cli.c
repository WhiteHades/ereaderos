/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "ereaderos.h"
#include "ereaderos-frontlight.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int ereaderos_frontlight_main(int argc, char **argv)
{
    const char *root = NULL;
    int index = 1, status;
    struct ereaderos_frontlight_result result;
    while (index < argc && !strncmp(argv[index], "--", 2)) {
        if (index + 1 >= argc) return 2;
        if (!strcmp(argv[index], "--sysfs")) root = argv[index + 1];
        else if (!strcmp(argv[index], "--profile")) {
            if (strcmp(argv[index + 1], "pw4-me9-day")) return 2;
        } else return 2;
        index += 2;
    }
    if (index >= argc) return 2;
    if (!strcmp(argv[index], "get") && index + 1 == argc) {
        status = ereaderos_frontlight_pw4_day_get(root, &result);
    } else if (!strcmp(argv[index], "set") && index + 2 == argc) {
        char *end;
        long level;
        const char *text = argv[index + 1];
        size_t digit = 0;
        if (!*text) return 2;
        if (text[0] == '-') digit = 1;
        if (!text[digit]) return 2;
        for (; text[digit]; ++digit)
            if (text[digit] < '0' || text[digit] > '9') return 2;
        errno = 0;
        level = strtol(text, &end, 10);
        if (errno || *end || level < 0 || level > 24) return 2;
        status = ereaderos_frontlight_pw4_day_set(root, (int)level, &result);
    } else return 2;
    printf("{\"code\":%d,\"system_errno\":%d,\"rollback_code\":%d,"
           "\"rollback_errno\":%d,\"outcome\":%d,\"previous_raw\":%d,"
           "\"requested_raw\":%d,\"observed_raw\":%d,\"observed_actual\":%d,"
           "\"level\":%d}\n",
           result.code, result.system_errno, result.rollback_code, result.rollback_errno,
           result.outcome, result.previous_raw, result.requested_raw,
           result.observed_raw, result.observed_actual, result.level);
    return status == 0 ? 0 : 1;
}
