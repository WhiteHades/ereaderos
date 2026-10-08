/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

static void json_bytes(const char *s, size_t length)
{
    putchar('"');
    for (size_t i = 0; i < length; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') printf("\\%c", c);
        else if (c < 32 || c >= 127) printf("\\u%04x", c);
        else putchar(c);
    }
    putchar('"');
}

int main(int argc, char **argv)
{
    (void)argv;
    if (argc != 1) return 2;
    const unsigned int axes[] = {ABS_MT_SLOT, ABS_MT_POSITION_X, ABS_MT_POSITION_Y};
    const char *keys[] = {"slot", "position_x", "position_y"};
    struct utsname kernel = {0};
    int kernel_result = uname(&kernel);
    int kernel_error = kernel_result < 0 ? errno : 0;
    unsigned int matches = 0;
    int matched_event = -1, matched_valid = 0;
    int scan_complete = kernel_result == 0;
    printf("{\"schema\":1,\"kernel\":{\"result\":%d,\"errno\":%d", kernel_result, kernel_error);
    if (kernel_result == 0) {
        printf(",\"sysname\":"); json_bytes(kernel.sysname, strnlen(kernel.sysname, sizeof(kernel.sysname)));
        printf(",\"release\":"); json_bytes(kernel.release, strnlen(kernel.release, sizeof(kernel.release)));
        printf(",\"machine\":"); json_bytes(kernel.machine, strnlen(kernel.machine, sizeof(kernel.machine)));
    }
    printf("},\"devices\":[");
    for (unsigned int i = 0; i < 8; ++i) {
        char path[32], name[256] = {0};
        snprintf(path, sizeof(path), "/dev/input/event%u", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
        int open_error = fd < 0 ? errno : 0;
        printf("%s{\"event\":%u,\"path\":\"%s\",\"open\":{\"result\":%d,\"errno\":%d}",
               i ? "," : "", i, path, fd < 0 ? -1 : 0, open_error);
        if (fd < 0) {
            if (open_error != ENOENT) scan_complete = 0;
            printf("}");
            continue;
        }
        struct stat st = {0};
        int stat_result = fstat(fd, &st);
        int stat_error = stat_result < 0 ? errno : 0;
        int character = stat_result == 0 && S_ISCHR(st.st_mode);
        int exact = 0, valid = 1;
        printf(",\"fstat\":{\"result\":%d,\"errno\":%d,\"character\":%s}",
               stat_result, stat_error, character ? "true" : "false");
        if (character) {
            int name_result = ioctl(fd, EVIOCGNAME(sizeof(name)), name);
            int name_error = name_result < 0 ? errno : 0;
            size_t length = strnlen(name, sizeof(name));
            int name_valid = name_result > 0 && name_result <= (int)sizeof(name) && length + 1 == (size_t)name_result;
            printf(",\"name\":{\"result\":%d,\"errno\":%d,\"valid\":%s", name_result, name_error, name_valid ? "true" : "false");
            if (name_result > 0) {
                printf(",\"bytes\":");
                json_bytes(name, name_valid ? length : name_result < (int)sizeof(name) ? (size_t)name_result : sizeof(name));
            }
            printf("}");
            if (!name_valid) scan_complete = 0;
            exact = name_valid && strcmp(name, "Goodix Capacitive TouchScreen") == 0;
            printf(",\"exact_modern_goodix\":%s", exact ? "true" : "false");
            for (unsigned int a = 0; a < 3; ++a) {
                struct input_absinfo info = {0};
                int result = ioctl(fd, EVIOCGABS(axes[a]), &info);
                int error = result < 0 ? errno : 0;
                int bounds = result == 0 && (a == 0 ? info.minimum >= 0 && info.maximum >= info.minimum && info.value >= info.minimum && info.value <= info.maximum : info.maximum > info.minimum);
                printf(",\"%s\":{\"result\":%d,\"errno\":%d,\"valid\":%s", keys[a], result, error, bounds ? "true" : "false");
                if (result == 0) printf(",\"minimum\":%d,\"maximum\":%d,\"current\":%d", info.minimum, info.maximum, info.value);
                printf("}");
                if (!bounds) valid = 0;
            }
        } else {
            scan_complete = 0;
            valid = 0;
        }
        int close_result = close(fd);
        int close_error = close_result < 0 ? errno : 0;
        printf(",\"close\":{\"result\":%d,\"errno\":%d}}", close_result, close_error);
        if (close_result < 0) { scan_complete = 0; valid = 0; }
        if (exact) { ++matches; matched_event = (int)i; matched_valid = valid; }
    }
    const char *status = matches > 1 ? "ambiguous" : !scan_complete ? "scan_incomplete" : matches == 0 ? "missing" : matched_valid ? "unique_valid" : "unique_invalid";
    printf("],\"selection\":{\"exact_matches\":%u,\"scan_complete\":%s,\"status\":\"%s\",\"event\":", matches, scan_complete ? "true" : "false", status);
    if (matches == 1) printf("%d", matched_event); else printf("null");
    printf("}}\n");
    if (fflush(stdout) != 0 || ferror(stdout)) return 1;
    return strcmp(status, "unique_valid") == 0 ? 0 : 1;
}
