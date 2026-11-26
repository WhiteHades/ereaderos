/* SPDX-License-Identifier: GPL-3.0-or-later */
/* One multi-call binary: ereaderosd, ereaderosctl and the native apps. */
#ifndef EREADEROS_H
#define EREADEROS_H
#include "ereaderos-c23.h"
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <stdio.h>
#include <string.h>

/* A book Discover gets, named "Title - Author" with the marks a FAT card refuses made plain: the worker
 * writes it by this name and Home finds it by the same. */
static inline void ereaderos_book_name(char *out, size_t size, const char *title, const char *author)
{
    snprintf(out, size, "%s - %s", title, author);
    for (char *c = out; *c; ++c) if (strchr(":/\\?*\"<>|", *c)) *c = c[1] == ' ' || !c[1] ? ' ' : '-';
}

#define EREADEROS_RUN "/run/ereaderos"
#define EREADEROS_CONTROL EREADEROS_RUN "/control"
#define EREADEROS_CONFIG "/mnt/us/ereaderos/config"
/* Each Kindle's USB link is EREADEROS_USB_NET N.0/24, N from its device id. */
#define EREADEROS_USB_NET "10.47."

int ereaderos_daemon_main(int argc, char **argv);
int ereaderos_ctl_main(int argc, char **argv);
int ereaderos_home_main(int argc, char **argv);
int ereaderos_localsend_main(int argc, char **argv);

uint64_t ereaderos_now_ms(void);
/* CRC-32 as zlib and U-Boot compute it. */
uint32_t ereaderos_crc32(const void *data, size_t length);
void ereaderos_random(void *out, size_t size);
/* One stable identity per Kindle, hashed from the SoC's fused unique ID: its
 * name, USB serial, MAC addresses, USB subnet and LocalSend fingerprint. */
uint64_t ereaderos_device_id(void);
/* Reads at most size - 1 bytes and terminates them; returns the count or -1. */
ssize_t ereaderos_read_file(const char *path, char *buffer, size_t size);
int ereaderos_write_file(const char *path, const char *value);
int ereaderos_net_up(const char *interface, const char *address, int prefix);
/* key=value lines in EREADEROS_CONFIG; returns 0 when the key is found. */
int ereaderos_config_get(const char *key, char *value, size_t size);
int ereaderos_config_set(const char *key, const char *value);
/* Night mode now: on, or within its hours when scheduled (dark=2). */
bool ereaderos_dark(void);

/* The device this runs on: its names in /dev and /sys, as data. */
enum { EREADEROS_LIGHT_MAX = 24 };
struct ereaderos_device {
    const char *compatible, *name, *panel, *touch, *touch_irq, *power_key, *cover, *light, *battery, *rtc, *udc;
    const char *wifi_driver, *wifi_host, *wifi_module, *wifi_options;
    short levels[EREADEROS_LIGHT_MAX + 1];
};
const struct ereaderos_device *ereaderos_device(void);
int ereaderos_light_get(void);
int ereaderos_light_set(int level);
int ereaderos_light_show(int level);
char ereaderos_process(pid_t pid, unsigned long long *since);
extern void (*ereaderos_warm_tick)(void);
struct ereaderos_battery { int percent, millivolts; bool charging, draining; };
bool ereaderos_battery(struct ereaderos_battery *battery);
int ereaderos_panel_portrait(int fd);

/* A/B boot: the kernel command line names a trial slot until it is confirmed. */
bool ereaderos_boot_is_trial(void);
int ereaderos_boot_confirm(void);
/* ereaderos-boot writes why here when a file the system needs is missing. */
#define EREADEROS_INCOMPLETE EREADEROS_RUN "/incomplete"
/* create: start an environment when none is saved; the assignments must then be complete. */
int ereaderos_boot_env_update(const char *assignments, bool create);
/* The whole environment as name=value lines; its length or -1. */
ssize_t ereaderos_boot_env_read(char *text, size_t size);
int ereaderos_boot_env_get(const char *name, char *value, size_t size);
/* One field of IDME, the factory data, read only; 0 when found. */
int ereaderos_idme_get(const char *name, char *value, size_t size);
/* Set while a trial boot ran; seen again by a normal boot, it means the trial failed. */
#define EREADEROS_RECOVERED EREADEROS_RUN "/recovered"

/* Sends one request to ereaderosd and reads its reply; returns 0 on a reply. */
int ereaderos_request(const char *request, char *reply, size_t size);

/* wpa_supplicant's control socket for wlan0. ereaderos_wpa_open connects a
 * socket of the caller's own; ereaderos_wpa sends one command
 * and reads its reply, skipping event lines; it returns the reply length or -1. */
#define EREADEROS_WPA "/run/wpa_supplicant/wlan0"
int ereaderos_wpa_open(void);
ssize_t ereaderos_wpa(const char *command, char *reply, size_t size);

/* ereaderosd only: the current book's sleep screen, then the saved screen on wake. */
int ereaderos_sleep_screen(bool show);
/* ereaderosd only: the screen that stays while the Kindle is off. */
int ereaderos_off_screen(bool empty);
/* ereaderosd only: a short notice over any app; NULL takes it away again. */
int ereaderos_notice(const char *text);

/* Launches an app in the foreground and waits; returns its exit status. */
int ereaderos_app_run(char *const argv[]);
int ereaderos_app_open(char *const argv[], const char *file);
void ereaderos_app_prewarm(char *const argv[], const char *file);
void ereaderos_memo_verify(const char *dir); /* the reader's checksum memo, checked again in the background once */
void ereaderos_warm_end(void);
int ereaderos_touch_open(int flags);
#define EREADEROS_WARM EREADEROS_RUN "/warm"
#define EREADEROS_LEFT EREADEROS_RUN "/left"
#define EREADEROS_OPEN EREADEROS_RUN "/open"
#define EREADEROS_WAKE EREADEROS_RUN "/wake"
#define EREADEROS_SHOWN EREADEROS_RUN "/shown" /* the book whose kept page the shell put on screen */
#endif
