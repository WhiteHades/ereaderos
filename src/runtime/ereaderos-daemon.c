/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ereaderosd: the one system supervisor. It owns the hardware watchdog, the
 * power key, sleep and wake, USB access, SSH, Wi-Fi and the foreground app,
 * all from one epoll loop with timerfd and signalfd. Nothing polls. */
#include "ereaderos.h"
#include "ereaderos-device-profile.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/watchdog.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <linux/netlink.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum { WATCHDOG_TIMEOUT_S = 16, WATCHDOG_PING_S = 4, TRIAL_CONFIRM_S = 30 };
enum { SSH, DHCP, SHARE, UI, WPA, DHCPC, CHILDREN };
enum { TAG_SIGNAL, TAG_WATCHDOG, TAG_IDLE, TAG_RESPAWN, TAG_KEY, TAG_CONTROL, TAG_CONFIRM, TAG_WPA, TAG_ATTACH, TAG_POWER, TAG_NOTICE };

struct child {
    const char *const *argv;
    pid_t pid;
    uint64_t started_ms;
    unsigned failures;
    bool off;                   /* not wanted now: Wi-Fi is off */
};

/* SSH on the USB cable only, with keys only: this Kindle's own host key, made
 * on first start, and the keys its owner puts in authorized_keys there. */
#define EREADEROS_SSH "/mnt/us/ereaderos/ssh"
static char ssh_listen[24];
static const char *const ssh_argv[] = {
    "/opt/koreader/dropbear", "-F", "-E", "-s", "-j", "-k", "-p", ssh_listen,
    "-R", "-r", EREADEROS_SSH "/host-key", "-D", EREADEROS_SSH, "-I", "0", NULL
};
static const char *const dhcp_argv[] = { "/usr/sbin/udhcpd", "-f", EREADEROS_RUN "/udhcpd.conf", NULL };
static const char *const share_argv[] = { "/usr/bin/ereaderos-localsend", NULL };
#define WIFI_CONFIG "/mnt/us/ereaderos/wifi.conf"
static const char *const wpa_argv[] = { "/usr/sbin/wpa_supplicant", "-i", "wlan0", "-D", "nl80211", "-c", WIFI_CONFIG, NULL };
/* The network's DHCP lease, with its time server; a wait of 60 s between failed
 * rounds, cut short by SIGUSR1 the moment wpa_supplicant reports a connection. */
static const char *const dhcpc_argv[] = { "/sbin/udhcpc", "-f", "-i", "wlan0", "-A", "60", "-O", "ntpsrv", NULL };
static const char *const ui_argv[] = { "/usr/bin/ereaderos-home", NULL };

static struct {
    int epoll, signal, watchdog, ping, idle, respawn, key, control, confirm, wpa, attach, power, notice;
    struct child child[CHILDREN];
    unsigned idle_minutes;
    unsigned long touch_irqs;
    uint64_t key_ignore_until_ms, key_down_ms;
    bool stopping, wifi, empty;
} d = { .epoll = -1, .watchdog = -1, .key = -1, .control = -1, .confirm = -1, .wpa = -1,
        .child = { { .argv = ssh_argv }, { .argv = dhcp_argv }, { .argv = share_argv }, { .argv = ui_argv },
                   { .argv = wpa_argv, .off = true }, { .argv = dhcpc_argv, .off = true } },
        .idle_minutes = 10 };

static void log_line(const char *format, ...)
{
    char line[256];
    va_list list;
    va_start(list, format);
    int length = vsnprintf(line, sizeof line - 1, format, list);
    va_end(list);
    if (length < 0) return;
    if ((size_t)length > sizeof line - 2) length = sizeof line - 2;
    line[length++] = '\n';
    /* /dev/kmsg keeps one bounded log for the whole system. */
    int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (fd >= 0) { (void)!write(fd, line, (size_t)length); close(fd); }
}

static int timer(void)
{
    return timerfd_create(CLOCK_BOOTTIME, TFD_NONBLOCK | TFD_CLOEXEC);
}

static void arm(int fd, uint64_t ms, uint64_t interval_ms)
{
    struct itimerspec when = {
        .it_value = { (time_t)(ms / 1000), (long)(ms % 1000) * 1000000 },
        .it_interval = { (time_t)(interval_ms / 1000), (long)(interval_ms % 1000) * 1000000 },
    };
    (void)timerfd_settime(fd, 0, &when, NULL);
}

static void watch(int fd, uint32_t tag)
{
    struct epoll_event event = { .events = EPOLLIN, .data.u32 = tag };
    (void)epoll_ctl(d.epoll, EPOLL_CTL_ADD, fd, &event);
}

static void drain(int fd)
{
    uint64_t buffer[8];
    while (read(fd, buffer, sizeof buffer) > 0) {}
}

static void ping(void)
{
    if (d.watchdog >= 0) (void)ioctl(d.watchdog, WDIOC_KEEPALIVE, 0);
}

static void watchdog_open(void)
{
    d.watchdog = open("/dev/watchdog0", O_WRONLY | O_CLOEXEC);
    if (d.watchdog < 0) { log_line("ereaderosd: no watchdog: %m"); return; }
    int timeout = WATCHDOG_TIMEOUT_S;
    (void)ioctl(d.watchdog, WDIOC_SETTIMEOUT, &timeout);
    ping();
    d.ping = timer();
    arm(d.ping, WATCHDOG_PING_S * 1000ULL, WATCHDOG_PING_S * 1000ULL);
    watch(d.ping, TAG_WATCHDOG);
}

/* ---- children ---------------------------------------------------------- */

static void spawn(struct child *c)
{
    pid_t pid = fork();
    if (pid < 0) return;
    if (pid == 0) {
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        setsid();
        execv(c->argv[0], (char *const *)c->argv);
        _exit(127);
    }
    c->pid = pid;
    c->started_ms = ereaderos_now_ms();
}

static void respawn_due(void)
{
    uint64_t now = ereaderos_now_ms(), next = 0;
    for (int i = 0; i < CHILDREN; ++i) {
        struct child *c = &d.child[i];
        if (c->pid || c->off || d.stopping) continue;
        uint64_t delay = 1000ULL << (c->failures < 5 ? c->failures : 5);
        uint64_t due = c->started_ms + delay;
        if (now >= due) spawn(c);
        else if (!next || due - now < next) next = due - now;
    }
    if (next) arm(d.respawn, next, 0);
}

static void reap(void)
{
    struct signalfd_siginfo info;
    while (read(d.signal, &info, sizeof info) == sizeof info) {
        if (info.ssi_signo == SIGTERM || info.ssi_signo == SIGINT) d.stopping = true;
    }
    int status;
    pid_t pid;
    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        for (int i = 0; i < CHILDREN; ++i) {
            struct child *c = &d.child[i];
            if (c->pid != pid) continue;
            c->pid = 0;
            bool quick = ereaderos_now_ms() - c->started_ms < 10000;
            c->failures = quick ? c->failures + 1 : 0;
            log_line("ereaderosd: %s exited %d", c->argv[0], status);
        }
    }
    respawn_due();
}

/* ---- USB access -------------------------------------------------------- */

#define GADGET "/sys/kernel/config/usb_gadget/ereaderos"
static void usb_start(void)
{
    (void)mount("none", "/sys/kernel/config", "configfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);
    static const char *const dirs[] = {
        GADGET, GADGET "/strings/0x409", GADGET "/configs/c.1",
        GADGET "/configs/c.1/strings/0x409", GADGET "/functions/ncm.usb0",
    };
    for (size_t i = 0; i < sizeof dirs / sizeof *dirs; ++i) (void)mkdir(dirs[i], 0755);
    (void)ereaderos_write_file(GADGET "/idVendor", "0x0525");
    (void)ereaderos_write_file(GADGET "/idProduct", "0xa4a1");
    (void)ereaderos_write_file(GADGET "/strings/0x409/manufacturer", "ereaderOS");
    (void)ereaderos_write_file(GADGET "/strings/0x409/product", "ereaderOS");
    /* Every identifier comes from this Kindle's own ID, so two Kindles on one
     * computer get their own serial, MAC addresses and USB subnet. */
    uint64_t id = ereaderos_device_id();
    unsigned b[5];
    for (int i = 0; i < 5; ++i) b[i] = (unsigned)(id >> 8 * i & 0xff);
    char text[256];
    snprintf(text, sizeof text, "%016llx", (unsigned long long)id);
    (void)ereaderos_write_file(GADGET "/strings/0x409/serialnumber", text);
    snprintf(text, sizeof text, "kindle-%02x%02x", b[1], b[0]);
    (void)sethostname(text, strlen(text));
    (void)ereaderos_write_file(GADGET "/configs/c.1/strings/0x409/configuration", "NCM");
    (void)ereaderos_write_file(GADGET "/configs/c.1/MaxPower", "500");
    snprintf(text, sizeof text, "ee:49:%02x:%02x:%02x:%02x", b[3], b[2], b[1], b[0]);
    (void)ereaderos_write_file(GADGET "/functions/ncm.usb0/host_addr", text);
    text[3] = '1';
    (void)ereaderos_write_file(GADGET "/functions/ncm.usb0/dev_addr", text);
    (void)symlink(GADGET "/functions/ncm.usb0", GADGET "/configs/c.1/ncm.usb0");
    if (ereaderos_write_file(GADGET "/UDC", "ci_hdrc.0")) log_line("ereaderosd: USB gadget bind failed: %m");
    /* The computer gets one address, with no router or DNS, so its own internet
     * route stays untouched. The lease lives in RAM. */
    (void)mkdir(EREADEROS_RUN, 0700);
    (void)unlink(EREADEROS_RUN "/udhcpd.conf");
    snprintf(text, sizeof text, "interface usb0\nstart " EREADEROS_USB_NET "%u.1\nend " EREADEROS_USB_NET "%u.1\nmax_leases 1\nauto_time 0\n"
             "lease_file " EREADEROS_RUN "/udhcpd.leases\noption subnet 255.255.255.0\noption lease 864000\n", b[4], b[4]);
    (void)ereaderos_write_file(EREADEROS_RUN "/udhcpd.conf", text);
    char address[16];
    snprintf(address, sizeof address, EREADEROS_USB_NET "%u.2", b[4]);
    snprintf(ssh_listen, sizeof ssh_listen, "%s:2233", address);
    if (ereaderos_net_up("usb0", address, 24)) log_line("ereaderosd: usb0 address failed: %m");
}

/* ---- Wi-Fi --------------------------------------------------------------- */

#define WIFI_HOST "2190000.mmc"
#define SDHCI "/sys/bus/platform/drivers/sdhci-esdhc-imx/"

/* Runs a short helper to its end, such as modprobe. */
static void run(const char *const argv[])
{
    pid_t pid = fork();
    if (pid == 0) { execv(argv[0], (char *const *)argv); _exit(127); }
    if (pid > 0) (void)waitpid(pid, NULL, 0);
}

/* wpa_supplicant's events: a connection renews the DHCP lease at once. */
static void wpa_attach(void)
{
    char reply[16];
    if (d.wpa < 0 && (d.wpa = ereaderos_wpa_open("events")) >= 0 &&
        (send(d.wpa, "ATTACH", 6, 0) != 6 || recv(d.wpa, reply, sizeof reply, 0) < 2)) { close(d.wpa); d.wpa = -1; }
    if (d.wpa >= 0) watch(d.wpa, TAG_WPA);
    else if (d.wifi) arm(d.attach, 1000, 0);
}

static void on_wpa(void)
{
    char event[512];
    ssize_t n;
    while ((n = recv(d.wpa, event, sizeof event - 1, MSG_DONTWAIT)) > 0) {
        event[n] = '\0';
        if (strstr(event, "CTRL-EVENT-CONNECTED") && d.child[DHCPC].pid) kill(d.child[DHCPC].pid, SIGUSR1);
    }
    if (n == 0 || (n < 0 && errno != EAGAIN)) {
        (void)epoll_ctl(d.epoll, EPOLL_CTL_DEL, d.wpa, NULL);
        close(d.wpa);
        d.wpa = -1;
        if (d.wifi) arm(d.attach, 1000, 0);
    }
}

/* On: the SDIO host powers the chip, the driver loads its vendor part, then
 * wpa_supplicant and the DHCP client run. Off: they stop and the chip loses
 * power. The radio also rests while the Kindle sleeps. */
static void wifi_power(bool on)
{
    struct stat bound;
    bool powered = !stat(SDHCI WIFI_HOST, &bound);
    d.child[WPA].off = d.child[DHCPC].off = !on;
    if (on) {
        if (!powered) (void)ereaderos_write_file(SDHCI "bind", WIFI_HOST);
        run((const char *const[]){ "/sbin/modprobe", "brcmfmac", NULL });
        if (access(WIFI_CONFIG, F_OK))
            (void)ereaderos_write_file(WIFI_CONFIG, "ctrl_interface=/run/wpa_supplicant\nupdate_config=1\n"
                                       "preassoc_mac_addr=1\npmf=1\nsae_pwe=2\n");
        d.child[WPA].failures = d.child[DHCPC].failures = 0;
        respawn_due();
        arm(d.attach, 1000, 0);
        return;
    }
    if (d.wpa >= 0) { (void)epoll_ctl(d.epoll, EPOLL_CTL_DEL, d.wpa, NULL); close(d.wpa); d.wpa = -1; }
    for (int i = WPA; i <= DHCPC; ++i)
        if (d.child[i].pid) kill(-d.child[i].pid, SIGTERM);
    if (powered) (void)ereaderos_write_file(SDHCI "unbind", WIFI_HOST);
}

static void wifi_set(bool on)
{
    d.wifi = on;
    (void)ereaderos_config_set("wifi", on ? "1" : "0");
    wifi_power(on);
}

/* LocalSend receives only while the owner wants it. */
static void receive_set(bool on)
{
    (void)ereaderos_config_set("localsend", on ? "1" : "0");
    d.child[SHARE].off = !on;
    if (!on && d.child[SHARE].pid) kill(-d.child[SHARE].pid, SIGTERM);
    d.child[SHARE].failures = 0;
    respawn_due();
}

/* Network hardening, as the usual baselines set it: no redirects or source
 * routes, reverse path checks, SYN cookies and no replies to broadcast pings. */
static void harden(void)
{
    static const char *const off[] = { "conf/all/accept_redirects", "conf/default/accept_redirects", "conf/all/send_redirects",
        "conf/default/send_redirects", "conf/all/accept_source_route", "conf/default/accept_source_route" };
    static const char *const on[] = { "conf/all/rp_filter", "conf/default/rp_filter", "tcp_syncookies", "icmp_echo_ignore_broadcasts" };
    char path[96];
    for (size_t i = 0; i < sizeof off / sizeof *off; ++i)
        snprintf(path, sizeof path, "/proc/sys/net/ipv4/%s", off[i]), (void)ereaderos_write_file(path, "0");
    for (size_t i = 0; i < sizeof on / sizeof *on; ++i)
        snprintf(path, sizeof path, "/proc/sys/net/ipv4/%s", on[i]), (void)ereaderos_write_file(path, "1");
}

/* ---- power key, idle and sleep ----------------------------------------- */

static int open_named_input(const char *wanted)
{
    for (int i = 0; i < 8; ++i) {
        char path[32], name[64] = "";
        snprintf(path, sizeof path, "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        if (ioctl(fd, EVIOCGNAME(sizeof name - 1), name) >= 0 && !strcmp(name, wanted))
            return fd;
        close(fd);
    }
    return -1;
}

static unsigned long touch_irqs(void)
{
    char buffer[4096];
    unsigned long count = 0;
    ssize_t n = ereaderos_read_file("/proc/interrupts", buffer, sizeof buffer);
    if (n <= 0) return 0;
    char *line = strstr(buffer, "gt967");
    if (!line) return 0;
    while (line > buffer && line[-1] != '\n') --line;
    if (sscanf(line, "%*[^:]: %lu", &count) != 1) return 0;
    return count;
}

/* A computer that enumerated the USB gadget keeps the Kindle awake, as a
 * connected drive does; a wall charger never configures it. */
static bool usb_host_connected(void)
{
    char state[16];
    return ereaderos_read_file("/sys/class/udc/ci_hdrc.0/state", state, sizeof state) > 0 &&
           !strncmp(state, "configured", 10);
}

static void idle_rearm(void)
{
    d.touch_irqs = touch_irqs();
    if (d.idle_minutes) arm(d.idle, d.idle_minutes * 60000ULL, 0);
    else arm(d.idle, 0, 0);
}

static long rtc_seconds(void)
{
    char buffer[32];
    if (ereaderos_read_file("/sys/class/rtc/rtc0/since_epoch", buffer, sizeof buffer) <= 0)
        return -1;
    return strtol(buffer, NULL, 10);
}

/* The EPDC driver comes back from sleep in its landscape default mode. */
static void restore_display(void)
{
    struct ereaderos_device_mode mode;
    int fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    if (fd < 0 || ereaderos_device_profile_initialize_native_mode(fd, &mode))
        log_line("ereaderosd: display mode restore failed");
    if (fd >= 0) close(fd);
}

#define BATTERY "/sys/class/power_supply/bd71827_bat/"
enum { BATTERY_LOW = 10, BATTERY_VERY_LOW = 5, BATTERY_EMPTY = 2, LOW_SLEEP_S = 3600 };

/* Percent left while the battery drains, 100 while it charges. The gauge rests
 * in sleep and starts from zero, so the cell's live voltage has to agree: 3.8 V
 * is not low, 3.6 V not empty, and 3.4 V is empty whatever the gauge says. */
static int battery_left(void)
{
    char status[16], volts[16], percent[8];
    if (ereaderos_read_file(BATTERY "status", status, sizeof status) <= 0 || strncmp(status, "Discharging", 11) ||
        ereaderos_read_file(BATTERY "voltage_now", volts, sizeof volts) <= 0 ||
        ereaderos_read_file(BATTERY "capacity", percent, sizeof percent) <= 0) return 100;
    long uv = atol(volts);
    int left = atoi(percent);
    if (uv > 3800000) return 100;
    if (uv <= 3400000) return 0;
    return left <= BATTERY_EMPTY && uv > 3600000 ? BATTERY_EMPTY + 1 : left;
}

static void power_down(bool off);
static void battery_empty(void)
{
    log_line("ereaderosd: battery empty");
    d.empty = true;
    power_down(true);
}

/* The kernel reports every percent and every change of the charger. */
static void on_power(void)
{
    static int told = 100;
    char event[2048];
    bool battery = false;
    for (ssize_t n; (n = recv(d.power, event, sizeof event - 1, MSG_DONTWAIT)) > 0;)
        battery |= memmem(event, (size_t)n, "bd71827", 7) != NULL;
    int left = battery ? battery_left() : told;
    if (left <= BATTERY_EMPTY) { battery_empty(); return; }
    int level = left <= BATTERY_VERY_LOW ? BATTERY_VERY_LOW : left <= BATTERY_LOW ? BATTERY_LOW : 100;
    if (level < told) {
        char text[64];
        snprintf(text, sizeof text, "Battery at %d%%. Charge your Kindle soon.", left);
        if (ereaderos_notice(text) == 0) arm(d.notice, 8000, 0);
    }
    told = level;
}

static void power_open(void)
{
    d.power = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_KOBJECT_UEVENT);
    struct sockaddr_nl address = { .nl_family = AF_NETLINK, .nl_groups = 1 };
    if (d.power < 0 || bind(d.power, (struct sockaddr *)&address, sizeof address)) log_line("ereaderosd: no battery events: %m");
    else watch(d.power, TAG_POWER);
    d.notice = timer();
    watch(d.notice, TAG_NOTICE);
}

/* Blocks until the device wakes. The e-ink panel keeps the last frame, the
 * kernel freezes every task, and the PMIC driver leaves only the power key
 * and the RTC as wake sources. */
static int sleep_now(unsigned wake_after_s, char *report, size_t size)
{
    char light[16] = "0";
    static const char backlight[] = "/sys/class/backlight/bl/brightness";
    (void)ereaderos_read_file(backlight, light, sizeof light);
    (void)ereaderos_write_file(backlight, "0");
    if (ereaderos_sleep_screen(true) < 0) log_line("ereaderosd: sleep screen failed");
    if (d.wifi) wifi_power(false);
    sync();
    /* A low battery is checked each hour, so an empty one ends in a clean power off. */
    long before = rtc_seconds(), started;
    bool check;
    int result = -1;
    do {
        check = !wake_after_s && battery_left() <= BATTERY_LOW;
        if (wake_after_s || check) {
            char when[16];
            snprintf(when, sizeof when, "+%u", check ? LOW_SLEEP_S : wake_after_s);
            (void)ereaderos_write_file("/sys/class/rtc/rtc0/wakealarm", "0");
            (void)ereaderos_write_file("/sys/class/rtc/rtc0/wakealarm", when);
        }
        started = rtc_seconds();
        for (int attempt = 0; attempt < 3 && (result = ereaderos_write_file("/sys/power/state", "mem")); ++attempt) {
            ping();
            struct timespec pause = { 0, 300000000 };
            nanosleep(&pause, NULL);
        }
        ping();
        check = check && !result && rtc_seconds() - started >= LOW_SLEEP_S - 1;
    } while (check && battery_left() > BATTERY_EMPTY);
    if (check) { restore_display(); battery_empty(); return 0; }
    /* Light first: the e-ink refresh that restores the screen takes ~0.4 s. */
    (void)ereaderos_write_file(backlight, light);
    restore_display();
    if (d.wifi) wifi_power(true);
    if (ereaderos_sleep_screen(false) < 0) log_line("ereaderosd: screen restore failed");
    long after = rtc_seconds();
    (void)ereaderos_write_file("/sys/class/rtc/rtc0/wakealarm", "0");
    char irq[16] = "?";
    (void)ereaderos_read_file("/sys/power/pm_wakeup_irq", irq, sizeof irq);
    irq[strcspn(irq, "\n")] = 0;
    drain(d.key);
    d.key_ignore_until_ms = ereaderos_now_ms() + 800;
    idle_rearm();
    snprintf(report, size, "%s slept=%lds wake_irq=%s", result ? "failed" : "awake",
             before >= 0 && after >= before ? after - before : -1L, irq);
    log_line("ereaderosd: %s", report);
    return result;
}

static void on_key(void)
{
    struct input_event event;
    while (read(d.key, &event, sizeof event) == sizeof event) {
        if (event.type != EV_KEY || event.code != KEY_POWER) continue;
        uint64_t now = ereaderos_now_ms();
        if (now < d.key_ignore_until_ms) continue;
        if (event.value == 1) { d.key_down_ms = now; continue; }
        if (event.value != 0 || !d.key_down_ms) continue;
        d.key_down_ms = 0;
        char report[96];
        (void)sleep_now(0, report, sizeof report);
    }
}

static void on_idle(void)
{
    drain(d.idle);
    unsigned long irqs = touch_irqs();
    if (irqs != d.touch_irqs || usb_host_connected()) { idle_rearm(); return; }
    char report[96];
    (void)sleep_now(0, report, sizeof report);
}

/* ---- control ----------------------------------------------------------- */

static void control_open(void)
{
    (void)mkdir(EREADEROS_RUN, 0700);
    (void)unlink(EREADEROS_CONTROL);
    d.control = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    struct sockaddr_un address = { .sun_family = AF_UNIX };
    memcpy(address.sun_path, EREADEROS_CONTROL, sizeof EREADEROS_CONTROL);
    mode_t mask = umask(077);
    if (d.control < 0 || bind(d.control, (struct sockaddr *)&address, sizeof address) ||
        listen(d.control, 4)) log_line("ereaderosd: control socket failed: %m");
    umask(mask);
    watch(d.control, TAG_CONTROL);
}

static void status(char *out, size_t size)
{
    char capacity[8] = "?", charging[16] = "?";
    (void)ereaderos_read_file(BATTERY "capacity", capacity, sizeof capacity);
    (void)ereaderos_read_file(BATTERY "status", charging, sizeof charging);
    capacity[strcspn(capacity, "\n")] = 0;
    charging[strcspn(charging, "\n")] = 0;
    snprintf(out, size, "battery=%s%% %s ui=%d ssh=%d idle_minutes=%u watchdog=%s wifi=%s",
             capacity, charging, d.child[UI].pid, d.child[SSH].pid, d.idle_minutes,
             d.watchdog >= 0 ? "owned" : "none", d.wifi ? "on" : "off");
}

static void stop_ui(void)
{
    if (d.child[UI].pid) kill(-d.child[UI].pid, SIGTERM);
}

/* Apps first, so their files are closed; then the user partition goes
 * read-only, which also marks the FAT volume clean for the next mount. */
static void power_down(bool off)
{
    d.stopping = true;
    for (int i = 0; i < CHILDREN; ++i)
        if (d.child[i].pid) kill(-d.child[i].pid, SIGTERM);
    for (int waited = 0; waited < 30; ++waited) {
        bool alive = false;
        for (int i = 0; i < CHILDREN; ++i) alive |= d.child[i].pid != 0;
        if (!alive) break;
        struct timespec pause = { 0, 100000000 };
        nanosleep(&pause, NULL);
        pid_t pid;
        while ((pid = waitpid(-1, NULL, WNOHANG)) > 0)
            for (int i = 0; i < CHILDREN; ++i) if (d.child[i].pid == pid) d.child[i].pid = 0;
    }
    if (off) (void)ereaderos_off_screen(d.empty);
    sync();
    if (mount(NULL, "/mnt/us", NULL, MS_REMOUNT | MS_RDONLY, NULL))
        log_line("ereaderosd: /mnt/us stays writable: %m");
    /* The clean-volume write goes through loop0 into mmcblk1p10's cache. */
    sync();
    if (d.watchdog >= 0) { (void)!write(d.watchdog, "V", 1); close(d.watchdog); }
    (void)reboot(off ? RB_POWER_OFF : RB_AUTOBOOT);
}

static void on_control(void)
{
    int client = accept4(d.control, NULL, NULL, SOCK_CLOEXEC);
    if (client < 0) return;
    char request[256] = "", reply[256] = "ok";
    struct timeval limit = { 2, 0 };
    (void)setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
    ssize_t n = read(client, request, sizeof request - 1);
    if (n > 0) {
        request[n] = 0;
        unsigned value = 0;
        if (!strcmp(request, "status")) status(reply, sizeof reply);
        else if (!strcmp(request, "sleep")) (void)sleep_now(0, reply, sizeof reply);
        else if (sscanf(request, "sleep %u", &value) == 1) (void)sleep_now(value, reply, sizeof reply);
        else if (sscanf(request, "idle %u", &value) == 1) { d.idle_minutes = value; idle_rearm(); }
        else if (!strcmp(request, "wifi on") || !strcmp(request, "wifi off")) wifi_set(request[6] == 'n');
        else if (!strcmp(request, "localsend on") || !strcmp(request, "localsend off")) receive_set(request[11] == 'n');
        else if (!strcmp(request, "restart-ui")) { d.child[UI].failures = 0; stop_ui(); }
        else if (!strcmp(request, "boot-confirm")) snprintf(reply, sizeof reply, "%s",
                     ereaderos_boot_confirm() ? "boot-confirm failed" : "confirmed");
        else if (!strcmp(request, "kindle-software")) {
            /* The Kindle software starts from now on; KUAL's Start ereaderOS comes back. */
            if (ereaderos_boot_env_update("bootcmd=run loadfailed\n", false)) snprintf(reply, sizeof reply, "failed");
            else { (void)!write(client, "ok", 2); close(client); power_down(false); return; }
        }
        else if (!strcmp(request, "reboot") || !strcmp(request, "poweroff")) {
            (void)!write(client, "ok", 2);
            close(client);
            power_down(request[0] == 'p');
            return;
        } else snprintf(reply, sizeof reply, "unknown: %.200s", request);
    }
    (void)!write(client, reply, strlen(reply));
    close(client);
}

/* A trial boot keeps itself only once the UI has run steadily. An unhealthy
 * trial reboots, and U-Boot then starts the previous system. */
static void on_confirm(void)
{
    static unsigned checks;
    drain(d.confirm);
    if (d.child[UI].pid && ereaderos_now_ms() - d.child[UI].started_ms > 10000) {
        log_line("ereaderosd: trial boot healthy: %s",
                 ereaderos_boot_confirm() ? "confirm failed" : "confirmed");
        return;
    }
    if (++checks < 6) { arm(d.confirm, 10000, 0); return; }
    log_line("ereaderosd: trial boot unhealthy, returning to the previous system");
    power_down(false);
}

int ereaderos_daemon_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGCHLD);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGPIPE);
    sigprocmask(SIG_BLOCK, &mask, NULL);
    d.epoll = epoll_create1(EPOLL_CLOEXEC);
    d.signal = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
    if (d.epoll < 0 || d.signal < 0) return 125;
    watchdog_open();
    watch(d.signal, TAG_SIGNAL);
    d.idle = timer();
    d.respawn = timer();
    watch(d.idle, TAG_IDLE);
    watch(d.respawn, TAG_RESPAWN);
    usb_start();
    d.key = open_named_input("bd71827-power");
    if (d.key >= 0) {
        (void)ioctl(d.key, EVIOCGRAB, 1);
        watch(d.key, TAG_KEY);
    } else log_line("ereaderosd: power key missing");
    control_open();
    power_open();
    (void)mkdir(EREADEROS_SSH, 0700);
    /* A normal boot that still finds a trial recorded follows a failed update:
     * Home says the previous system was restored, once. */
    char tried[64];
    if (!ereaderos_boot_is_trial() && !ereaderos_boot_env_get("ereaderos_trying", tried, sizeof tried) && *tried) {
        log_line("ereaderosd: trial %s failed; the previous system runs", tried);
        (void)ereaderos_write_file(EREADEROS_RECOVERED, tried);
        (void)ereaderos_boot_env_update("ereaderos_trying=\n", false);
    }
    char value[16];
    if (ereaderos_config_get("idle_minutes", value, sizeof value) == 0)
        d.idle_minutes = (unsigned)strtoul(value, NULL, 10);
    harden();
    /* Apps that talk to themselves over localhost need the loopback link. */
    if (ereaderos_net_up("lo", "127.0.0.1", 8)) log_line("ereaderosd: loopback failed: %m");
    d.child[SHARE].off = ereaderos_config_get("localsend", value, sizeof value) == 0 && value[0] == '0';
    d.attach = timer();
    watch(d.attach, TAG_ATTACH);
    for (int i = 0; i < CHILDREN; ++i) if (!d.child[i].off) spawn(&d.child[i]);
    d.wifi = ereaderos_config_get("wifi", value, sizeof value) == 0 && value[0] == '1';
    wifi_power(d.wifi);
    idle_rearm();
    if (ereaderos_boot_is_trial()) {
        d.confirm = timer();
        arm(d.confirm, TRIAL_CONFIRM_S * 1000ULL, 0);
        watch(d.confirm, TAG_CONFIRM);
    }
    while (!d.stopping) {
        struct epoll_event events[8];
        int n = epoll_wait(d.epoll, events, 8, -1);
        for (int i = 0; i < n; ++i) {
            switch (events[i].data.u32) {
            case TAG_SIGNAL: reap(); break;
            case TAG_WATCHDOG: drain(d.ping); ping(); break;
            case TAG_IDLE: on_idle(); break;
            case TAG_RESPAWN: drain(d.respawn); respawn_due(); break;
            case TAG_KEY: on_key(); break;
            case TAG_CONTROL: on_control(); break;
            case TAG_CONFIRM: on_confirm(); break;
            case TAG_WPA: on_wpa(); break;
            case TAG_ATTACH: drain(d.attach); wpa_attach(); break;
            case TAG_POWER: on_power(); break;
            case TAG_NOTICE: drain(d.notice); (void)ereaderos_notice(NULL); break;
            }
        }
    }
    for (int i = 0; i < CHILDREN; ++i)
        if (d.child[i].pid) kill(-d.child[i].pid, SIGTERM);
    if (d.watchdog >= 0) { (void)!write(d.watchdog, "V", 1); close(d.watchdog); }
    return 0;
}
