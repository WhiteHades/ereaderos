/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ereaderosctl: drive the device from a shell, locally or over SSH.
 *   status | sleep [SECONDS] | idle MINUTES | wifi on|off | localsend on|off
 *   restart-ui | boot-confirm | kindle-software
 *   reboot | poweroff        go to ereaderosd
 *   tap X Y                  one touch at screen pixels, sent to every reader
 *   hold X Y                 one touch held still for 0.8 s
 *   swipe X Y TO_X TO_Y      one contact moved across the screen
 *   drag X Y TO_X TO_Y       the same after it was held still for 0.7 s
 *   light [LEVEL]            the reading light, 0 to 24; prints the level
 *   idme NAME                print one field of the factory data
 *   boot-env [--create] FILE apply name=value lines to the U-Boot environment;
 *                            --create starts one when none is saved
 *   screenshot               the visible screen as a PGM image on stdout
 *   time-sync [SERVER]       set the clock and the RTC from network time
 *   panel                    at boot: turn the panel to portrait, light as remembered
 *   probe                    what a new device's entry in ereaderos-device.c needs
 *   waveform FILE            succeed only for a whole screen waveform */
#include "ereaderos.h"

#include <dirent.h>
#include <fcntl.h>
#include <glob.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/rtc.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static int touch_device(void)
{
    for (int i = 0; i < 8; ++i) {
        char path[32], name[64] = "";
        snprintf(path, sizeof path, "/dev/input/event%d", i);
        int fd = open(path, O_WRONLY | O_CLOEXEC);
        if (fd < 0) continue;
        if (ioctl(fd, EVIOCGNAME(sizeof name - 1), name) >= 0 && strstr(name, ereaderos_device()->touch)) return fd;
        close(fd);
    }
    return -1;
}

/* One contact from (x, y) to (to_x, to_y) in eight moves; a tap does not move. */
static int gesture(int x, int y, int to_x, int to_y, unsigned hold_us, unsigned lift_us)
{
    int fd = touch_device();
    if (fd < 0) { perror("ereaderosctl: touch device"); return 1; }
    const struct input_event e[] = {
        { .type = EV_ABS, .code = ABS_MT_SLOT, .value = 0 },
        { .type = EV_ABS, .code = ABS_MT_TRACKING_ID, .value = 1000 },
        { .type = EV_ABS, .code = ABS_MT_POSITION_X, .value = x },
        { .type = EV_ABS, .code = ABS_MT_POSITION_Y, .value = y },
        { .type = EV_KEY, .code = BTN_TOUCH, .value = 1 },
        { .type = EV_SYN, .code = SYN_REPORT },
    };
    bool ok = write(fd, e, sizeof e) == (ssize_t)sizeof e;
    usleep(lift_us);
    for (int step = 1; step <= 8 && (x != to_x || y != to_y); ++step) {
        const struct input_event move[] = {
            { .type = EV_ABS, .code = ABS_MT_POSITION_X, .value = x + (to_x - x) * step / 8 },
            { .type = EV_ABS, .code = ABS_MT_POSITION_Y, .value = y + (to_y - y) * step / 8 },
            { .type = EV_SYN, .code = SYN_REPORT },
        };
        usleep(15000);
        ok = write(fd, move, sizeof move) == (ssize_t)sizeof move && ok;
    }
    usleep(hold_us);
    const struct input_event up[] = {
        { .type = EV_ABS, .code = ABS_MT_SLOT, .value = 0 },
        { .type = EV_ABS, .code = ABS_MT_TRACKING_ID, .value = -1 },
        { .type = EV_KEY, .code = BTN_TOUCH, .value = 0 },
        { .type = EV_SYN, .code = SYN_REPORT },
    };
    ok = write(fd, up, sizeof up) == (ssize_t)sizeof up && ok;
    close(fd);
    return ok ? 0 : 1;
}

/* The EPDC framebuffer refuses read(); map it and copy the visible rows. */
static int screenshot(void)
{
    struct fb_var_screeninfo var;
    struct fb_fix_screeninfo fix;
    int fd = open("/dev/fb0", O_RDONLY | O_CLOEXEC);
    if (fd < 0 || ioctl(fd, FBIOGET_VSCREENINFO, &var) || ioctl(fd, FBIOGET_FSCREENINFO, &fix) ||
        var.bits_per_pixel != 8) { perror("ereaderosctl: framebuffer"); return 1; }
    const uint8_t *pixels = mmap(NULL, fix.smem_len, PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (pixels == MAP_FAILED) { perror("ereaderosctl: framebuffer map"); return 1; }
    printf("P5\n%u %u\n255\n", var.xres, var.yres);
    size_t first = (size_t)var.yoffset * fix.line_length + var.xoffset;
    for (unsigned row = 0; row < var.yres; ++row)
        if (fwrite(pixels + first + (size_t)row * fix.line_length, 1, var.xres, stdout) != var.xres) return 1;
    return fflush(stdout) ? 1 : 0;
}

/* Sets the light when a level is given, then reports it. */
static int light(const char *level)
{
    if (level && ereaderos_light_set(atoi(level))) { perror("ereaderosctl: light"); return 1; }
    return printf("%d\n", ereaderos_light_get()) < 0;
}

static int panel(void)
{
    char level[8];
    int fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    if (fd < 0 || ereaderos_panel_portrait(fd)) { perror("ereaderosctl: panel"); return 1; }
    if (!ereaderos_config_get("frontlight", level, sizeof level)) (void)ereaderos_light_set(atoi(level));
    return 0;
}

/* Names only, no serial numbers, so an owner can post the output as it is. */
static int probe(void)
{
    static const char *const files[] = {
        "/sys/firmware/devicetree/base/model", "/sys/firmware/devicetree/base/compatible", "/proc/version",
        "/sys/class/graphics/fb*/name", "/sys/class/graphics/fb*/virtual_size", "/sys/class/graphics/fb*/bits_per_pixel",
        "/sys/class/graphics/fb*/rotate", "/sys/class/input/event*/device/name", "/sys/class/backlight/*/max_brightness",
        "/sys/class/power_supply/*/type", "/sys/class/rtc/*/name", "/sys/class/udc/*/state", "/sys/class/net/*/operstate",
        "/sys/class/mmc_host/*/*/name", "/sys/bus/i2c/devices/*/name",
    };
    for (size_t i = 0; i < sizeof files / sizeof *files; ++i) {
        glob_t found;
        if (glob(files[i], 0, nullptr, &found)) continue;
        for (size_t k = 0; k < found.gl_pathc; ++k) {
            char text[256];
            ssize_t n = ereaderos_read_file(found.gl_pathv[k], text, sizeof text);
            for (ssize_t c = 0; c < n; ++c) if (text[c] < ' ') text[c] = ' ';
            if (n > 0) printf("%s: %s\n", found.gl_pathv[k], text);
        }
        globfree(&found);
    }
    return 0;
}

/* NTP counts seconds from 1900 in 32.32 fixed point. */
enum { NTP_UNIX = 2208988800U };
static double ntp_time(const uint8_t *p)
{
    uint32_t s = (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3], f = (uint32_t)p[4] << 24 | p[5] << 16 | p[6] << 8 | p[7];
    return (double)s - NTP_UNIX + f / 4294967296.0;
}
static double now_real(void)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (double)t.tv_sec + t.tv_nsec / 1e9;
}

/* The PMIC's RTC runs while the Kindle is off; boot reads the clock back from it. */
static int rtc_write(time_t now)
{
    DIR *dir = opendir("/sys/class/rtc");
    int result = -1;
    for (struct dirent *e; dir && result && (e = readdir(dir));) {
        char path[64], name[32] = "";
        snprintf(path, sizeof path, "/sys/class/rtc/%.16s/name", e->d_name);
        if (ereaderos_read_file(path, name, sizeof name) <= 0 || !strstr(name, ereaderos_device()->rtc)) continue;
        snprintf(path, sizeof path, "/dev/%.16s", e->d_name);
        struct tm tm;
        int fd = open(path, O_WRONLY | O_CLOEXEC);
        if (fd >= 0 && gmtime_r(&now, &tm)) result = ioctl(fd, RTC_SET_TIME, &(struct rtc_time){
            .tm_sec = tm.tm_sec, .tm_min = tm.tm_min, .tm_hour = tm.tm_hour,
            .tm_mday = tm.tm_mday, .tm_mon = tm.tm_mon, .tm_year = tm.tm_year });
        if (fd >= 0) close(fd);
    }
    if (dir) closedir(dir);
    return result;
}

/* SNTP (RFC 4330): one request to the network's time server, else the NTP pool.
 * The answer counts only when it echoes our request, comes from a synchronized
 * server and lands after this build; then the clock and the RTC move to it. */
static int time_sync(const char *server)
{
    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_DGRAM }, *found = nullptr;
    if (getaddrinfo(server && *server ? server : "pool.ntp.org", "123", &hints, &found)) { fputs("ereaderosctl: time server not found\n", stderr); return 1; }
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    struct timeval limit = { 3, 0 };
    uint8_t request[48] = { 0x23 }, reply[48];  /* version 4, client */
    if (fd < 0 || setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit) || connect(fd, found->ai_addr, found->ai_addrlen)) {
        if (fd >= 0) close(fd);
        freeaddrinfo(found);
        return 1;
    }
    freeaddrinfo(found);
    /* A random transmit time, as RFC 9109 advises: it identifies the reply
     * without telling the server our clock. */
    ereaderos_random(request + 40, 8);
    double sent = now_real();
    ssize_t n = send(fd, request, sizeof request, 0) == (ssize_t)sizeof request ? recv(fd, reply, sizeof reply, 0) : -1;
    double received = now_real();
    close(fd);
    if (n != (ssize_t)sizeof reply || memcmp(reply + 24, request + 40, 8) || (reply[0] & 7) != 4 ||
        reply[0] >> 6 == 3 || !reply[1] || reply[1] > 15) { fputs("ereaderosctl: no valid time answer\n", stderr); return 1; }
    /* NTP's offset: the server's receive and transmit times against ours. */
    double offset = ((ntp_time(reply + 32) - sent) + (ntp_time(reply + 40) - received)) / 2, server_now = now_real() + offset;
    if (server_now < 1793491200) { fputs("ereaderosctl: time answer is too old\n", stderr); return 1; }  /* 2026-11-01 */
    struct timespec t = { (time_t)server_now, (long)((server_now - (time_t)server_now) * 1e9) };
    if ((offset > 0.5 || offset < -0.5) && clock_settime(CLOCK_REALTIME, &t)) { perror("ereaderosctl: clock"); return 1; }
    if (rtc_write(t.tv_sec)) perror("ereaderosctl: rtc");
    printf("%+.3f s\n", offset);
    return 0;
}

/* The waveform's algorithm data, by the display driver's own rules
 * (wbf_validate_acd): every entry and payload in range and summing right. */
static uint8_t sum8(const uint8_t *p, size_t n) { uint8_t s = 0; while (n--) s += *p++; return s; }
static uint32_t le24(const uint8_t *p) { return p[0] | p[1] << 8 | (uint32_t)p[2] << 16; }
static bool acd_whole(const uint8_t *d, size_t size, size_t mc, size_t trc, uint32_t magic)
{
    size_t table = 4 * mc * trc;
    if (table > size) return false;
    for (size_t entry = 0; entry < table; entry += 4) {
        uint32_t address = le24(d + entry);
        if (!address) continue;
        if (sum8(d + entry, 3) != d[entry + 3] || address < magic || address - magic > size - table) return false;
        size_t head = table + (address - magic);
        if (size - head < 4 || sum8(d + head, 3) != d[head + 3]) return false;
        size_t np = d[head + 2];
        if (np > (size - head - 4) / 4) return false;
        for (size_t i = 1; i <= np; ++i) {
            size_t at = head + 4 * i;
            if (sum8(d + at, 3) != d[at + 3] || (address = le24(d + at)) < magic) return false;
            size_t payload = table + (address - magic);
            if (payload > size || size - payload < 3) return false;
            size_t length = d[payload] | d[payload + 1] << 8;
            if (!length || length > size - payload - 3 || sum8(d + payload, length + 2) != d[payload + length + 2]) return false;
        }
    }
    return true;
}

/* Whether the display driver would take this waveform: the header's own sum,
 * then every table, offset and algorithm entry it follows lying inside the file
 * and summing right. The driver cannot be offered a second file, so a cut or
 * foreign one fails here first and the next copy gets its turn. The rules are
 * the driver's own (mxc_epdc_prepare_waveform, epdc_parse_awf_data). */
static int waveform(const char *path)
{
    enum { MOST = 4 << 20, HEADER = 48, TABLE = 260 };
    uint8_t *d = malloc(MOST + 1);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    size_t n = 0;
    for (ssize_t got; d && fd >= 0 && n <= MOST && (got = read(fd, d + n, MOST + 1 - n)) > 0;) n += (size_t)got;
    if (fd >= 0) close(fd);
    bool ok = d && n >= 64 << 10 && n <= MOST;
    uint8_t sum = ok ? sum8(d + 32, HEADER - 33) : 0;
    size_t mc = ok ? d[37] + 1u : 0, trc = ok ? d[38] + 1u : 0, flags = ok ? d[39] : 0, xwia = ok ? le24(d + 28) : 0;
    size_t at = HEADER + trc + 1, size = n - at;
    ok = ok && sum == d[HEADER - 1] && flags <= 3 && at < n;
    if (ok && flags) {
        size_t entries = mc + (flags == 1 ? 2 : flags == 2 ? 2 + !!xwia : 3 + !!xwia);
        uint64_t o[TABLE] = {};
        ok = entries <= TABLE && 8 * entries <= size;
        if (ok) {
            const uint8_t *b = d + at;
            size_t table = 8 * entries;
            for (size_t i = 0; i < entries; ++i) memcpy(&o[i], b + 8 * i, 8);
            for (size_t i = 0; ok && i < mc; ++i) ok = o[i] >= table && o[i] <= size;
            uint64_t first = o[0], xwi = xwia ? o[mc + flags] : size, end = o[mc + 1], acd = o[mc + (flags == 3)];
            uint64_t magic = o[mc + (flags == 3 ? 2 : 1)];
            ok = ok && xwi >= first && xwi <= size;
            if (ok && flags != 2) ok = o[mc] >= first && o[mc] <= end && end <= size && end - o[mc] == (uint64_t)mc * trc * 16;
            if (ok && flags >= 2) ok = acd >= first && acd <= xwi && magic <= 0xffffffffu && acd_whole(b + acd, xwi - acd, mc, trc, (uint32_t)magic);
            if (ok && flags == 3) ok = end == acd;
        }
    }
    free(d);
    return ok ? 0 : 1;
}

int ereaderos_ctl_main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "waveform")) return waveform(argv[2]);
    if ((argc == 2 || argc == 3) && !strcmp(argv[1], "time-sync")) return time_sync(argc == 3 ? argv[2] : nullptr);
    if ((argc == 2 || argc == 3) && !strcmp(argv[1], "light")) return light(argc == 3 ? argv[2] : nullptr);
    if (argc == 2 && !strcmp(argv[1], "panel")) return panel();
    if (argc == 2 && !strcmp(argv[1], "probe")) return probe();
    if (argc == 2 && !strcmp(argv[1], "screenshot")) return screenshot();
    if (argc == 3 && !strcmp(argv[1], "record") && !strcmp(argv[2], "on")) { /* Home keeps each refresh from now */
        int fd = open(EREADEROS_RUN "/record.new", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        return fd < 0 || close(fd) || rename(EREADEROS_RUN "/record.new", EREADEROS_RUN "/record");
    }
    if (argc == 3 && !strcmp(argv[1], "record") && !strcmp(argv[2], "off")) { /* Home stops; what it kept stays as record.kept */
        (void)unlink(EREADEROS_RUN "/record.kept");
        return link(EREADEROS_RUN "/record", EREADEROS_RUN "/record.kept") || unlink(EREADEROS_RUN "/record");
    }
    if (argc == 4 && !strcmp(argv[1], "tap")) return gesture(atoi(argv[2]), atoi(argv[3]), atoi(argv[2]), atoi(argv[3]), 60000, 0);
    if (argc == 4 && !strcmp(argv[1], "hold")) return gesture(atoi(argv[2]), atoi(argv[3]), atoi(argv[2]), atoi(argv[3]), 800000, 0);
    if (argc == 6 && (!strcmp(argv[1], "swipe") || !strcmp(argv[1], "drag")))
        return gesture(atoi(argv[2]), atoi(argv[3]), atoi(argv[4]), atoi(argv[5]), 60000, argv[1][0] == 'd' ? 700000 : 0);
    if (argc == 3 && !strcmp(argv[1], "idme")) {
        char value[256];
        if (ereaderos_idme_get(argv[2], value, sizeof value)) return 1;
        puts(value);
        return 0;
    }
    bool create = argc == 4 && !strcmp(argv[2], "--create");
    if ((argc == 3 || create) && !strcmp(argv[1], "boot-env")) {
        char lines[6144];
        if (ereaderos_read_file(argv[argc - 1], lines, sizeof lines) <= 0 || ereaderos_boot_env_update(lines, create)) {
            perror("ereaderosctl: boot-env");
            return 1;
        }
        return 0;
    }
    if (argc < 2) {
        fputs("usage: ereaderosctl status|sleep [S]|idle M|wifi on|off|localsend on|off|restart-ui|boot-confirm|kindle-software|reboot|poweroff|tap X Y|hold X Y|swipe X Y X2 Y2|light [L]|idme NAME|boot-env [--create] FILE|screenshot|record on|off|time-sync [SERVER]|panel|probe|waveform FILE\n", stderr);
        return 2;
    }
    char request[256] = "";
    size_t used = 0;
    for (int i = 1; i < argc; ++i) {
        int n = snprintf(request + used, sizeof request - used, "%s%s", i > 1 ? " " : "", argv[i]);
        if (n < 0 || (size_t)n >= sizeof request - used) return 2;
        used += (size_t)n;
    }
    char reply[256];
    if (ereaderos_request(request, reply, sizeof reply)) {
        perror("ereaderosctl: ereaderosd");
        return 1;
    }
    puts(reply);
    return strncmp(reply, "unknown", 7) && strncmp(reply, "failed", 6) ? 0 : 1;
}
