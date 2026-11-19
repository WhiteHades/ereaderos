/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "ereaderos.h"

#include <stdio.h>
#include <string.h>

static const struct { const char *name; int (*run)(int, char **); } commands[] = {
    { "ereaderosd", ereaderos_daemon_main },
    { "ereaderosctl", ereaderos_ctl_main },
    { "ereaderos-home", ereaderos_home_main },
    { "ereaderos-files", ereaderos_files_main },
    { "ereaderos-settings", ereaderos_settings_main },
    { "ereaderos-frontlight", ereaderos_frontlight_main },
    { "ereaderos-device-profile", ereaderos_device_profile_main },
};

int main(int argc, char **argv)
{
    const char *name = argc ? strrchr(argv[0], '/') : NULL;
    name = name ? name + 1 : argc ? argv[0] : "";
    for (size_t i = 0; i < sizeof commands / sizeof *commands; ++i)
        if (!strcmp(name, commands[i].name)) return commands[i].run(argc, argv);
    if (argc > 1)
        for (size_t i = 0; i < sizeof commands / sizeof *commands; ++i)
            if (!strcmp(argv[1], commands[i].name)) return commands[i].run(argc - 1, argv + 1);
    fputs("ereaderos: run as ereaderosd, ereaderosctl or an app name\n", stderr);
    return 2;
}
