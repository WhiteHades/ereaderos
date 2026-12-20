/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ereaderosd: the one system supervisor. It owns the hardware watchdog, the
 * power key, sleep and wake, USB access, SSH, Wi-Fi and the foreground app,
 * all from one epoll loop with timerfd and signalfd. Nothing polls. */
#include "ereaderos.h"

#include <dirent.h>
#include <errno.h>
#include <ftw.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/watchdog.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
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
#include <sys/inotify.h>
#include "ereaderos-crcmemo.h"

enum { WATCHDOG_TIMEOUT_S = 16, WATCHDOG_PING_S = 4, TRIAL_CONFIRM_S = 30 };
enum { SSH, DHCP, SHARE, UI, WPA, DHCPC, FILES, CHILDREN };
enum { TAG_SIGNAL, TAG_WATCHDOG, TAG_IDLE, TAG_RESPAWN, TAG_KEY, TAG_CONTROL, TAG_CONFIRM, TAG_WPA, TAG_ATTACH, TAG_POWER, TAG_NOTICE, TAG_USB, TAG_COVER, TAG_MEMO };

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
/* The books partition as files on the cable, beside the network link. */
static const char *const files_argv[] = { "/usr/sbin/umtprd", "-conf", EREADEROS_RUN "/umtprd.conf", NULL };
static const char *const ui_argv[] = { "/usr/bin/ereaderos-home", NULL };

static struct {
    int epoll, signal, watchdog, ping, idle, respawn, key, cover, control, confirm, wpa, attach, power, notice, usb;
    struct child child[CHILDREN];
    unsigned idle_minutes;
    unsigned long touch_irqs;
    uint64_t key_ignore_until_ms, key_down_ms;
    bool stopping, wifi, empty;
} d = { .epoll = -1, .watchdog = -1, .key = -1, .cover = -1, .control = -1, .confirm = -1, .wpa = -1,
        .child = { { .argv = ssh_argv, .off = true }, { .argv = dhcp_argv, .off = true }, { .argv = share_argv }, { .argv = ui_argv },
                   { .argv = wpa_argv, .off = true }, { .argv = dhcpc_argv, .off = true }, { .argv = files_argv } },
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

/* The reader's checksum memo (ereaderos-crcmemo.h) trusts a book in the boot that read it whole; on FAT
 * nothing a write leaves behind proves it happened, so the folders of the books it names are watched,
 * and a book written, replaced or removed loses its line at once. The memo's own writes rewatch. */
#define MEMO_DIR "/mnt/us/koreader/cache/cr3cache"
static struct { int fd, cache, n, wd[CRC_MEMO_LINES]; char dir[CRC_MEMO_LINES][256]; } memo; /* zero, so it costs no file space: memo_start sets every field before use */

static void memo_rewatch(void)
{
    char *buf = malloc(CRC_MEMO_BYTES + 1), *at = buf, *line;
    struct crc_memo seen;
    size_t length;
    for (int i = 0; i < memo.n; ++i) (void)inotify_rm_watch(memo.fd, memo.wd[i]);
    memo.n = 0;
    if (!buf) return;
    crc_memo_read(MEMO_DIR, buf);
    while (crc_memo_next(&at, &seen, &line, &length)) {
        /* A line is trusted only while its folder is watched, and only for the bytes the book had once the
         * watch stood: a folder that cannot be watched whole, or a book changed before, loses its line. */
        char dir[256];
        char *slash = (size_t)snprintf(dir, sizeof dir, "%s", seen.path) < sizeof dir ? strrchr(dir, '/') : nullptr;
        bool held = slash && slash != dir;
        if (held) {
            *slash = '\0';
            int k = 0;
            while (k < memo.n && strcmp(memo.dir[k], dir)) ++k;
            int wd = k < memo.n ? memo.wd[k] : memo.n < CRC_MEMO_LINES ? inotify_add_watch(memo.fd, dir, IN_CLOSE_WRITE | IN_MOVED_TO | IN_MOVED_FROM | IN_DELETE) : -1;
            held = wd >= 0 && wd != memo.cache;
            if (held && k == memo.n) memo.wd[memo.n] = wd, memcpy(memo.dir[memo.n++], dir, sizeof dir);
        }
        struct crc_memo now;
        int fd = held ? open(seen.path, O_RDONLY | O_CLOEXEC) : -1;
        held = fd >= 0 && crc_memo_identity(fd, seen.path, &now) && (now.boot = seen.boot, now.crc = seen.crc, crc_memo_same(&now, &seen));
        if (fd >= 0) close(fd);
        if (!held) crc_memo_forget(MEMO_DIR, seen.path); /* its own write comes back here, with this line gone */
    }
    free(buf);
}

static void memo_start(void)
{
    (void)mkdir("/mnt/us/koreader/cache", 0755), (void)mkdir(MEMO_DIR, 0755); /* KOReader's own, made early so it can be watched */
    if ((memo.fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC)) < 0) return;
    memo.cache = inotify_add_watch(memo.fd, MEMO_DIR, IN_CLOSE_WRITE | IN_MOVED_TO);
    memo_rewatch();
}

static void on_memo(void)
{
    alignas(struct inotify_event) char events[4096];
    bool again = false;
    for (ssize_t got; (got = read(memo.fd, events, sizeof events)) > 0;)
        for (char *e = events; e < events + got; e += sizeof(struct inotify_event) + ((struct inotify_event *)e)->len) {
            const struct inotify_event *ev = (const struct inotify_event *)e;
            if (ev->mask & IN_Q_OVERFLOW) { (void)unlink(MEMO_DIR "/" CRC_MEMO_NAME), again = true; continue; } /* writes lost: trust none */
            if (!ev->len) continue;
            if (ev->wd == memo.cache) { again |= !strcmp(ev->name, CRC_MEMO_NAME); continue; }
            for (int k = 0; k < memo.n; ++k)
                if (memo.wd[k] == ev->wd) {
                    char path[512];
                    snprintf(path, sizeof path, "%s/%s", memo.dir[k], ev->name);
                    crc_memo_forget(MEMO_DIR, path);
                }
        }
    if (again) memo_rewatch();
}

static bool drain(int fd)
{
    uint64_t buffer[8];
    bool any = false;
    while (read(fd, buffer, sizeof buffer) > 0) any = true;
    return any;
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
    ereaderos_warm_tick = ping; /* a reader still saving keeps the watchdog fed while it is waited for */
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
    /* no_disconnect: the cable's network survives a restart of the file server. */
    (void)mkdir("/dev/ffs-mtp", 0700);
    if (mkdir(GADGET "/functions/ffs.mtp", 0755) || mount("mtp", "/dev/ffs-mtp", "functionfs", MS_NOSUID | MS_NOEXEC, "no_disconnect=1") ||
        symlink(GADGET "/functions/ffs.mtp", GADGET "/configs/c.1/ffs.mtp")) { log_line("ereaderosd: no USB files: %m"); d.child[FILES].off = true; }
    char conf[768];
    snprintf(conf, sizeof conf, "loop_on_disconnect 1\nstorage \"/mnt/us\" \"Kindle\" \"rw\"\nshow_hidden_files 0x0\numask 022\n"
             "manufacturer \"ereaderOS\"\nproduct \"Kindle %02X%02X\"\nserial \"%016llx\"\nfirmware_version \"0.0.1\"\ninterface \"MTP\"\n"
             "usb_vendor_id 0x0525\nusb_product_id 0xa4a1\nusb_class 0x6\nusb_subclass 0x1\nusb_protocol 0x1\nusb_dev_version 0x3008\n"
             "usb_functionfs_mode 0x1\nusb_dev_path \"/dev/ffs-mtp/ep0\"\nusb_epin_path \"/dev/ffs-mtp/ep1\"\nusb_epout_path \"/dev/ffs-mtp/ep2\"\n"
             "usb_epint_path \"/dev/ffs-mtp/ep3\"\nusb_max_packet_size 0x200\n", b[1], b[0], (unsigned long long)id);
    /* The computer gets one address, with no router or DNS, so its own internet
     * route stays untouched. The lease lives in RAM. */
    (void)mkdir(EREADEROS_RUN, 0700);
    (void)ereaderos_write_file(EREADEROS_RUN "/umtprd.conf", conf);
    (void)unlink(EREADEROS_RUN "/udhcpd.conf");
    snprintf(text, sizeof text, "interface usb0\nstart " EREADEROS_USB_NET "%u.1\nend " EREADEROS_USB_NET "%u.1\nmax_leases 1\nauto_time 0\n"
             "lease_file " EREADEROS_RUN "/udhcpd.leases\noption subnet 255.255.255.0\noption lease 864000\n", b[4], b[4]);
    (void)ereaderos_write_file(EREADEROS_RUN "/udhcpd.conf", text);
    snprintf(ssh_listen, sizeof ssh_listen, EREADEROS_USB_NET "%u.2:2233", b[4]);
}

/* The gadget binds once the file server has described itself, at most 3 s
 * after the start; without it the cable still brings the network. The network
 * link exists from then on, so its address, SSH and DHCP follow. */
static void usb_bind(void)
{
    static int tries;
    if (!ereaderos_write_file(GADGET "/UDC", ereaderos_device()->udc)) {
        char address[24];
        snprintf(address, sizeof address, "%.*s", (int)strcspn(ssh_listen, ":"), ssh_listen);
        if (ereaderos_net_up("usb0", address, 24)) log_line("ereaderosd: usb0 address failed: %m");
        d.child[SSH].off = d.child[DHCP].off = false;
        respawn_due();
        return;
    }
    if (++tries == 30) { (void)unlink(GADGET "/configs/c.1/ffs.mtp"); d.child[FILES].off = true; log_line("ereaderosd: no USB files"); }
    if (tries < 40) arm(d.usb, 100, 0);
    else log_line("ereaderosd: USB gadget bind failed: %m");
}

/* ---- Wi-Fi --------------------------------------------------------------- */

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
    if (d.wpa < 0 && (d.wpa = ereaderos_wpa_open()) >= 0 &&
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
    const struct ereaderos_device *device = ereaderos_device();
    char path[128];
    snprintf(path, sizeof path, "%s%s", device->wifi_driver, device->wifi_host);
    bool powered = !access(path, F_OK);
    snprintf(path, sizeof path, "%s%s", device->wifi_driver, on ? "bind" : "unbind");
    d.child[WPA].off = d.child[DHCPC].off = !on;
    if (on) {
        if (!powered) (void)ereaderos_write_file(path, device->wifi_host);
        run((const char *const[]){ "/sbin/modprobe", device->wifi_module, device->wifi_options, NULL }); /* options may be none */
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
    if (powered) (void)ereaderos_write_file(path, device->wifi_host);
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
    char *line = strstr(buffer, ereaderos_device()->touch_irq);
    if (!line) return 0;
    while (line > buffer && line[-1] != '\n') --line;
    if (sscanf(line, "%*[^:]: %lu", &count) != 1) return 0;
    return count;
}

/* A PC may suspend the bus between transfers. ChipIdea retains the negotiated
 * speed then, while a charger can report suspended without negotiating one. */
static bool usb_host_connected(void)
{
    char path[64], state[16];
    snprintf(path, sizeof path, "/sys/class/udc/%s/state", ereaderos_device()->udc);
    if (ereaderos_read_file(path, state, sizeof state) <= 0) return false;
    if (!strncmp(state, "configured", 10)) return true;
    if (strncmp(state, "suspended", 9)) return false;
    snprintf(path, sizeof path, "/sys/class/udc/%s/current_speed", ereaderos_device()->udc);
    return ereaderos_read_file(path, state, sizeof state) > 0 && strstr(state, "-speed");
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
    int fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    if (fd < 0 || ereaderos_panel_portrait(fd))
        log_line("ereaderosd: display mode restore failed");
    if (fd >= 0) close(fd);
}

enum { BATTERY_LOW = 10, BATTERY_VERY_LOW = 5, BATTERY_EMPTY = 2, LOW_SLEEP_S = 3600, CHARGE_SLEEP_S = 600, CHARGED_MV = 3800 };

/* Percent left while the battery drains, 100 while it charges. The gauge rests
 * in sleep and starts from zero, so the cell's live voltage has to agree: 3.8 V
 * is not low, 3.6 V not empty, and 3.4 V is empty whatever the gauge says. */
static int battery_left(void)
{
    struct ereaderos_battery b;
    if (!ereaderos_battery(&b) || !b.draining || b.millivolts > 3800) return 100;
    if (b.millivolts <= 3400) return 0;
    return b.percent <= BATTERY_EMPTY && b.millivolts > 3600 ? BATTERY_EMPTY + 1 : b.percent;
}

enum owner { KEEP_ALL, RESTORE_SETTINGS, RESET_SETTINGS, ERASE_ALL };
static void power_down(bool off, enum owner how);
/* On the cable an empty battery charges with the Kindle asleep: the PMIC will not
 * cut power with the cable in, so a power off there restarts it, and a running
 * system can take more than a computer's port gives. */
static int sleep_now(unsigned wake_after_s, bool charging, char *report, size_t size);
static void battery_empty(void)
{
    struct ereaderos_battery b = {};
    char report[96];
    bool cable = ereaderos_battery(&b) && b.cable;
    log_line("ereaderosd: battery empty%s", cable ? " on the cable, charging asleep" : "");
    if (cable) (void)sleep_now(0, true, report, sizeof report);
    else d.empty = true, power_down(true, KEEP_ALL);
}

/* The kernel reports every percent and every change of the charger. */
static void on_power(void)
{
    static int told = 100;
    char event[2048];
    bool battery = false;
    for (ssize_t n; (n = recv(d.power, event, sizeof event - 1, MSG_DONTWAIT)) > 0;)
        battery |= memmem(event, (size_t)n, "power_supply", 12) || memmem(event, (size_t)n, "BATTERY=", 8);
    int left = battery ? battery_left() : told;
    if (left <= BATTERY_EMPTY) { battery_empty(); return; }
    int level = left <= BATTERY_VERY_LOW ? BATTERY_VERY_LOW : left <= BATTERY_LOW ? BATTERY_LOW : 100;
    if (level < told) {
        char text[64];
        snprintf(text, sizeof text, "Battery at %d%%", left);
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

/* Whether a magnetic cover is closed, where one is wanted. A sensor counts once
 * it was seen open: one that is stuck, or read the wrong way, changes nothing. */
static bool cover_wanted(void)
{
    char wanted[8];
    return ereaderos_config_get("cover", wanted, sizeof wanted) || *wanted != '0';
}
static int cover_state(void)
{
    unsigned long on = 0;
    if (d.cover < 0 || ioctl(d.cover, EVIOCGSW(sizeof on), &on) < 0) return -1;
    return !!(on & 1UL << SW_LID);
}
static bool cover_closed(void)
{
    static bool opened;
    int state = cover_state();
    opened |= state == 0;
    return opened && state == 1 && cover_wanted();
}

/* The interface holds still while the sleep screen is up, so nothing draws over it: Home's group, then every
 * running process of Home's session in any group (a reader resuming, or left behind when Home ended). Each is
 * held by a pidfd, so only the very process stopped is continued, and only those it stopped. */
static void hold_ui(bool still)
{
    static int held[128];
    static size_t held_n;
    pid_t home = d.child[UI].pid;
    if (!still) { /* the held ones first: by the time Home looks, a reader that is stopped stopped itself */
        for (size_t i = 0; i < held_n; ++i) (void)syscall(424 /* pidfd_send_signal */, held[i], SIGCONT, nullptr, 0), close(held[i]);
        held_n = 0;
        if (home) kill(-home, SIGCONT);
        return;
    }
    if (!home) return;
    kill(-home, SIGSTOP);
    DIR *proc = opendir("/proc");
    for (struct dirent *e; proc && (e = readdir(proc)) && held_n < sizeof held / sizeof *held;) {
        char path[64], stat[256], *at;
        pid_t pid = (pid_t)atoi(e->d_name);
        snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
        if (pid <= 1 || pid == home || ereaderos_read_file(path, stat, sizeof stat) <= 0 || !(at = strrchr(stat, ')'))) continue;
        int group = 0, session = 0;
        char state = at[2];
        /* Any of the session still running, in Home's group or not: a reader may join the group after its stop was sent. */
        if (sscanf(at + 4, "%*d %d %d", &group, &session) != 2 || session != home || state == 'T' || state == 't' || state == 'Z') continue;
        int fd = (int)syscall(434 /* pidfd_open */, pid, 0); /* the process itself, from here on */
        if (fd >= 0 && !syscall(424, fd, SIGSTOP, nullptr, 0)) held[held_n++] = fd;
        else if (fd >= 0) close(fd);
    }
    if (proc) closedir(proc);
}

/* The release that started sleep can still have a trailing SYN_REPORT.
 * Only a fresh press during the display refresh should cancel suspension. */
static bool power_pressed(void)
{
    struct input_event event;
    while (read(d.key, &event, sizeof event) == sizeof event)
        if (event.type == EV_KEY && event.code == KEY_POWER && event.value == 1) return true;
    return false;
}

/* Blocks until the device wakes. The e-ink panel keeps the last frame, the
 * kernel freezes every task, and only the power key, the cover and the RTC wake
 * it. A cover that closes on a sleeping device wakes the kernel and nothing
 * else; the power key always wakes, whatever the cover's sensor says. While it
 * charges an empty battery, nothing but the charge or the cable coming out does. */
static int sleep_now(unsigned wake_after_s, bool charging, char *report, size_t size)
{
    /* The interface stops first, so a finger moving the light cannot relight it; the light wakes as remembered,
     * which Settings, quick controls and KOReader all keep, not as a slide that was still under a finger. */
    char light[16] = "0", level[8];
    hold_ui(true);
    const char *backlight = ereaderos_device()->light;
    (void)ereaderos_read_file(backlight, light, sizeof light);
    if (!ereaderos_config_get("frontlight", level, sizeof level) && atoi(level) >= 0 && atoi(level) <= EREADEROS_LIGHT_MAX)
        snprintf(light, sizeof light, "%d", ereaderos_device()->levels[atoi(level)]);
    (void)ereaderos_write_file(backlight, "0");
    if (ereaderos_sleep_screen(charging ? EREADEROS_REST_CHARGING : EREADEROS_REST_ASLEEP) < 0) log_line("ereaderosd: sleep screen failed");
    if (d.wifi) wifi_power(false);
    sync();
    /* A low battery is checked each hour, so an empty one ends in a clean power off, or charges on the cable
     * until it holds 3.8 V there, which lifts the cell a little above what it holds. */
    long before = rtc_seconds(), started;
    bool check, again, empty;
    int result = -1;
    /* A cover that is not wanted never wakes the Kindle: the kernel is told, not asked after. */
    (void)ereaderos_write_file("/sys/devices/platform/cover/power/wakeup", cover_wanted() ? "enabled" : "disabled");
    do {
        check = !wake_after_s && (charging || battery_left() <= BATTERY_LOW);
        unsigned period = charging ? CHARGE_SLEEP_S : check ? LOW_SLEEP_S : wake_after_s;
        if (period) {
            char when[16];
            snprintf(when, sizeof when, "+%u", period);
            (void)ereaderos_write_file("/sys/class/rtc/rtc0/wakealarm", "0");
            if (ereaderos_write_file("/sys/class/rtc/rtc0/wakealarm", when) && wake_after_s)
                goto resume;
        }
        started = rtc_seconds();
        for (int attempt = 0; attempt < 3; ++attempt) {
            if (!charging && (power_pressed() ||
                (d.cover >= 0 && drain(d.cover) && cover_wanted() && cover_state() == 0))) {
                result = 0;
                goto resume;
            }
            result = ereaderos_write_file("/sys/power/state", "mem");
            if (!result) break;
            ping();
            struct timespec pause = { 0, 300000000 };
            nanosleep(&pause, NULL);
        }
        ping();
        struct ereaderos_battery b = {};
        (void)ereaderos_battery(&b);
        check = check && !result && started >= 0 && rtc_seconds() - started >= (long)period - 1;
        empty = (charging ? !b.cable : check) && battery_left() <= BATTERY_EMPTY;
        /* A power press wins even if the hourly alarm went off at the same time. */
        again = charging ? b.cable && b.millivolts < CHARGED_MV
                         : !empty && !result && !wake_after_s && (check || cover_closed()) && !poll(&(struct pollfd){ d.key, POLLIN, 0 }, 1, 100);
    } while (again);
    if (empty) { restore_display(); battery_empty(); return 0; }
resume:
    /* Light first: the e-ink refresh that restores the screen takes ~0.4 s. */
    (void)ereaderos_write_file(backlight, light);
    restore_display();
    if (d.wifi) wifi_power(true);
    if (ereaderos_pin_set()) /* the PIN before anything: Home asks for it, the page under stays unseen */
        (void)ereaderos_write_file(EREADEROS_LOCKED ".new", "1"), (void)rename(EREADEROS_LOCKED ".new", EREADEROS_LOCKED);
    if (ereaderos_sleep_screen(EREADEROS_REST_AWAKE) < 0) log_line("ereaderosd: screen restore failed");
    hold_ui(false);
    long after = rtc_seconds();
    (void)ereaderos_write_file("/sys/class/rtc/rtc0/wakealarm", "0");
    drain(d.key);
    d.key_down_ms = 0;
    if (d.cover >= 0) drain(d.cover);
    d.key_ignore_until_ms = ereaderos_now_ms() + 800;
    idle_rearm();
    snprintf(report, size, "%s slept=%lds", result ? "failed" : "awake", before >= 0 && after >= before ? after - before : -1L);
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
        (void)sleep_now(0, false, report, sizeof report);
    }
}

/* A wake can drain the cover and rearm the timer before their turn in the same epoll batch. */
static void on_cover(void)
{
    if (!drain(d.cover)) return;
    char report[96];
    if (cover_closed()) (void)sleep_now(0, false, report, sizeof report);
}

static void on_idle(void)
{
    if (!drain(d.idle)) return;
    unsigned long irqs = touch_irqs();
    if (irqs != d.touch_irqs || usb_host_connected()) { idle_rearm(); return; }
    char report[96];
    (void)sleep_now(0, false, report, sizeof report);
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
    struct ereaderos_battery b = {};
    (void)ereaderos_battery(&b);
    int lid = cover_state();
    snprintf(out, size, "battery=%d%% %s ui=%d ssh=%d idle_minutes=%u watchdog=%s wifi=%s cover=%s",
             b.percent, b.charging ? "charging" : b.draining ? "draining" : "full", d.child[UI].pid, d.child[SSH].pid, d.idle_minutes,
             d.watchdog >= 0 ? "owned" : "none", d.wifi ? "on" : "off",
             lid < 0 ? "unavailable" : !cover_wanted() ? "off" : lid ? "closed" : "open");
}

/* A warm app has its own group, so the shell's signals miss it: it ends with the shell. */
static void stop_ui(void)
{
    ereaderos_warm_end();
    if (d.child[UI].pid) kill(-d.child[UI].pid, SIGTERM);
}

/* What the owner asked to change with every app stopped: settings put back from those kept aside, settings
 * made new (books, notes, positions and collections stay), or all the owner put on the Kindle erased.
 * ereaderOS's system (its slots in /mnt/us/.ereaderos) and KUAL (extensions) are never touched. */
static int erase(const char *path, const struct stat *, int, struct FTW *walk) { if (walk->level) (void)remove(path); return 0; } /* all inside, on past one that stays */
static bool copy_whole(const char *from, const char *to)
{
    int in = open(from, O_RDONLY | O_CLOEXEC);
    if (in < 0) return false;
    char fresh[160], buffer[65536];
    snprintf(fresh, sizeof fresh, "%s.new", to);
    int out = open(fresh, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    bool ok = out >= 0;
    for (ssize_t n; ok && (n = read(in, buffer, sizeof buffer)) != 0;) ok = n > 0 && write(out, buffer, (size_t)n) == n;
    ok = ok && !fsync(out);
    close(in);
    if (out >= 0) close(out);
    if (!ok || rename(fresh, to)) { (void)unlink(fresh); return false; }
    return true;
}
static void owner_change(enum owner how)
{
    char kept[128];
    /* A setting not kept was not there, so it goes; one that will not copy stays as it is, and the
     * collections, the library's, stay whatever was kept. */
    for (size_t i = 0; how == RESTORE_SETTINGS && i < EREADEROS_SETTINGS_FILES; ++i)
        if (ereaderos_kept_setting(i, kept), !copy_whole(kept, ereaderos_settings_files[i]) && i + 1 < EREADEROS_SETTINGS_FILES && access(kept, F_OK) && errno == ENOENT)
            (void)unlink(ereaderos_settings_files[i]);
    for (size_t i = 0; how == RESET_SETTINGS && i + 1 < EREADEROS_SETTINGS_FILES; ++i) (void)unlink(ereaderos_settings_files[i]);
    static const char *const owners[] = { "/mnt/us/documents", "/mnt/us/koreader", "/mnt/us/ereaderos", "/mnt/us/screensavers", "/mnt/us/apps",
                                          "/mnt/us/.config", "/mnt/us/.local/share", "/mnt/us/.cache" };
    for (size_t i = 0; how == ERASE_ALL && i < sizeof owners / sizeof *owners; ++i) (void)nftw(owners[i], erase, 16, FTW_DEPTH | FTW_PHYS);
    if (how != KEEP_ALL) log_line("ereaderosd: owner's %s done", how == RESTORE_SETTINGS ? "restore" : how == RESET_SETTINGS ? "reset" : "erase");
}

/* Apps first, so their files are closed; then the user partition goes
 * read-only, which also marks the FAT volume clean for the next mount. */
static void power_down(bool off, enum owner how)
{
    d.stopping = true;
    ereaderos_warm_end();
    for (int i = 0; i < CHILDREN; ++i)
        if (d.child[i].pid) kill(-d.child[i].pid, SIGTERM);
    hold_ui(false); /* a held one would not hear it */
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
    owner_change(how); /* every app has ended: none writes its settings back */
    if (off) (void)ereaderos_sleep_screen(d.empty ? EREADEROS_REST_EMPTY : EREADEROS_REST_OFF);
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
        else if (!strcmp(request, "sleep")) (void)sleep_now(0, false, reply, sizeof reply);
        else if (sscanf(request, "sleep %u", &value) == 1) (void)sleep_now(value, false, reply, sizeof reply);
        else if (sscanf(request, "idle %u", &value) == 1) { d.idle_minutes = value; idle_rearm(); }
        else if (!strcmp(request, "wifi on") || !strcmp(request, "wifi off")) wifi_set(request[6] == 'n');
        else if (!strcmp(request, "localsend on") || !strcmp(request, "localsend off")) receive_set(request[11] == 'n');
        else if (!strcmp(request, "restart-ui")) { d.child[UI].failures = 0; stop_ui(); }
        else if (!strcmp(request, "boot-confirm")) snprintf(reply, sizeof reply, "%s",
                     ereaderos_boot_confirm() ? "boot-confirm failed" : "confirmed");
        else if (!strcmp(request, "kindle-software")) {
            /* The Kindle software starts from now on; KUAL's Start ereaderOS comes back. */
            if (ereaderos_boot_env_update("bootcmd=run loadfailed\n", false)) snprintf(reply, sizeof reply, "failed");
            else { (void)!write(client, "ok", 2); close(client); power_down(false, KEEP_ALL); return; }
        }
        else if (!strcmp(request, "settings restore") || !strcmp(request, "settings reset") || !strcmp(request, "erase everything")) {
            enum owner how = !strcmp(request, "erase everything") ? ERASE_ALL : !strcmp(request, "settings restore") ? RESTORE_SETTINGS : RESET_SETTINGS;
            struct stat kept;
            if (how == RESTORE_SETTINGS && stat(EREADEROS_KEPT_SETTINGS "/config", &kept)) snprintf(reply, sizeof reply, "failed");
            else { (void)!write(client, "ok", 2); close(client); power_down(false, how); return; }
        }
        else if (!strcmp(request, "reboot") || !strcmp(request, "poweroff")) {
            (void)!write(client, "ok", 2);
            close(client);
            power_down(request[0] == 'p', KEEP_ALL);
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
    if (d.child[UI].pid && ereaderos_now_ms() - d.child[UI].started_ms > 10000 && !ereaderos_boot_confirm()) {
        log_line("ereaderosd: trial boot healthy: confirmed");
        return;
    }
    if (++checks < 6) { arm(d.confirm, 10000, 0); return; }
    log_line("ereaderosd: trial boot unhealthy, returning to the previous system");
    power_down(false, KEEP_ALL);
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
    d.cover = open_named_input(ereaderos_device()->cover);
    if (d.cover >= 0) watch(d.cover, TAG_COVER);
    (void)cover_closed();
    d.key = open_named_input(ereaderos_device()->power_key);
    if (d.key >= 0) {
        (void)ioctl(d.key, EVIOCGRAB, 1);
        watch(d.key, TAG_KEY);
    } else log_line("ereaderosd: power key missing");
    control_open();
    power_open();
    memo_start();
    if (memo.fd >= 0) watch(memo.fd, TAG_MEMO);
    (void)mkdir(EREADEROS_SSH, 0700);
    /* A normal boot that still finds a trial recorded follows a failed update:
     * Home says the previous system was restored, once. */
    char tried[64];
    if (!ereaderos_boot_is_trial() && !ereaderos_boot_env_get("ereaderos_trying", tried, sizeof tried) && *tried) {
        log_line("ereaderosd: trial %s failed; the previous system runs", tried);
        (void)ereaderos_write_file(EREADEROS_RECOVERED, tried);
        (void)ereaderos_boot_env_update("ereaderos_trying=\n", false);
    }
    /* A system that stays but has lost its panel's waveform shows nothing, so
     * the Kindle software starts instead, as Settings' own way back does;
     * KUAL's Start ereaderOS returns. A trial goes back by itself. */
    char why[256] = "";
    if (!ereaderos_boot_is_trial() && ereaderos_read_file(EREADEROS_INCOMPLETE, why, sizeof why) > 0 && strstr(why, "no panel") &&
        !ereaderos_boot_env_update("bootcmd=run loadfailed\n", false)) {
        log_line("ereaderosd: no panel; starting the Kindle software");
        power_down(false, KEEP_ALL);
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
    d.usb = timer();
    watch(d.usb, TAG_USB);
    arm(d.usb, 60, 0);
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
            case TAG_COVER: on_cover(); break;
            case TAG_CONTROL: on_control(); break;
            case TAG_CONFIRM: on_confirm(); break;
            case TAG_WPA: on_wpa(); break;
            case TAG_ATTACH: drain(d.attach); wpa_attach(); break;
            case TAG_POWER: on_power(); break;
            case TAG_USB: drain(d.usb); usb_bind(); break;
            case TAG_NOTICE: drain(d.notice); (void)ereaderos_notice(NULL); break;
            case TAG_MEMO: on_memo(); break;
            }
        }
    }
    for (int i = 0; i < CHILDREN; ++i)
        if (d.child[i].pid) kill(-d.child[i].pid, SIGTERM);
    if (d.watchdog >= 0) { (void)!write(d.watchdog, "V", 1); close(d.watchdog); }
    return 0;
}
