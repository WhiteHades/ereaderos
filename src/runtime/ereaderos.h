/* SPDX-License-Identifier: GPL-3.0-or-later */
/* One multi-call binary: ereaderosd, ereaderosctl and the native apps. */
#ifndef EREADEROS_H
#define EREADEROS_H
#include "ereaderos-c23.h"
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline int ereaderos_fold(unsigned char c) { return (unsigned)(c - 'A') < 26 ? c + 32 : c; }
/* Text as search reads it: lower case, and a Latin letter without its accent, so Été reads ete. */
static inline int ereaderos_fold_into(const char *t, char out[256])
{
    static const char upper[] = "aaaaaaaceeeeiiiidnooooo*ouuuuyts", lower[] = "aaaaaaaceeeeiiiidnooooo/ouuuuyty",
        extended[] = "aaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiiiiijjkkkllllllllllnnnnnnnnnoooooooorrrrrrssssssssttttttuuuuuuuuuuuuwwyyyzzzzzzs";
    int n = 0;
    for (const unsigned char *p = (const unsigned char *)t; *p && n < 255; ++p)
        if (*p == 0xc3 && p[1] >= 0x80 && p[1] <= 0xbf) out[n++] = (p[1] < 0xa0 ? upper : lower)[p[1] & 31], ++p;
        else if ((*p == 0xc4 || *p == 0xc5) && p[1] >= 0x80 && p[1] <= 0xbf) out[n++] = extended[(*p - 0xc4) << 6 | (p[1] & 63)], ++p; /* ř reads r */
        else if ((*p == 0xcc || (*p == 0xcd && p[1] <= 0xaf)) && p[1] >= 0x80) ++p; /* an accent written apart from its letter */
        else out[n++] = (char)ereaderos_fold(*p);
    out[n] = '\0';
    return n;
}

/* A title or an author as two books are compared, whoever offers them: search's folding, then letters
 * and digits only; a title loses a leading article and its subtitle, an author is kept to the family
 * name ("Dumas, Alexandre" and "Alexandre Dumas" both read dumas). */
static inline void ereaderos_book_key(const char *text, bool title, char out[256])
{
    char f[256];
    ereaderos_fold_into(text, f);
    if (title) f[strcspn(f, ":;(")] = '\0';
    else if (strchr(f, ',')) *strchr(f, ',') = '\0'; /* "Family, Given" */
    else { char *last = strrchr(f, ' '); if (last && last[1]) memmove(f, last + 1, strlen(last)); } /* "Given Family" */
    const char *from = f;
    static const char *const articles[] = { "the ", "a ", "an " };
    for (size_t k = 0; title && k < 3; ++k) if (!strncmp(from, articles[k], strlen(articles[k]))) { from += strlen(articles[k]); break; }
    int n = 0;
    for (const char *c = from; *c && n < 255; ++c) if ((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9')) out[n++] = *c;
    out[n] = '\0';
}

/* The formats Discover offers, the ones readers use most (never plain text, which has no chapters or cover), all of which KOReader opens here; a book has some
 * of them, one bit each, shown in this order and the first it has picked. Each source's EPUB is the one it
 * advises. */
enum { EREADEROS_EPUB, EREADEROS_MOBI, EREADEROS_PDF, EREADEROS_FORMATS };
static const struct { const char *code, *label, *ext; } ereaderos_formats[EREADEROS_FORMATS] = {
    { "epub", "EPUB", "epub" }, { "mobi", "MOBI", "mobi" }, { "pdf", "PDF", "pdf" },
};
/* What a book has when its source did not say: every book, from either source, comes as EPUB. */
static inline unsigned ereaderos_formats_of(const char *id) { (void)id; return 1u << EREADEROS_EPUB; }
enum { EREADEROS_FOUND = 56 }; /* one page of Discover at most: Standard Ebooks' 24 and Gutenberg's 32 */

/* A book Discover gets, named "Title - Author" with the marks a FAT card refuses made plain: the worker
 * writes it by this name and Home finds it by the same. */
static inline void ereaderos_book_name(char *out, size_t size, const char *title, const char *author)
{
    snprintf(out, size, "%s - %s", title, author);
    for (char *c = out; *c; ++c) if (strchr(":/\\?*\"<>|", *c)) *c = c[1] == ' ' || !c[1] ? ' ' : '-';
}

/* Free dictionaries KOReader looks words up in, each unpacked into its own folder of its dictionary folder. */
#define EREADEROS_DICTS "/mnt/us/koreader/data/dict/"
static const struct { const char *id, *name, *detail, *url; } ereaderos_dictionaries[] = {
    { "gcide", "English", "108,121 words, 15 MB", "https://build.koreader.rocks/download/dict/gcide.tar.gz" },
    { "wiktionary-en", "English, larger", "462,079 words, 22 MB",
      "https://github.com/Vuizur/Wiktionary-Dictionaries/raw/master/English-English%20Wiktionary%20dictionary%20stardict.tar.gz" },
};
enum { EREADEROS_DICTIONARIES = sizeof ereaderos_dictionaries / sizeof *ereaderos_dictionaries };

/* The owner's settings, as Settings keeps them aside in EREADEROS_KEPT_SETTINGS by their file names; the
 * last, KOReader's collections, belongs to the library and survives a reset. */
#define EREADEROS_KEPT_SETTINGS "/mnt/us/ereaderos/backup"
static const char *const ereaderos_settings_files[] = { "/mnt/us/ereaderos/config", "/mnt/us/ereaderos/wifi.conf",
    "/mnt/us/koreader/settings.reader.lua", "/mnt/us/koreader/settings/collection.lua" };
enum { EREADEROS_SETTINGS_FILES = sizeof ereaderos_settings_files / sizeof *ereaderos_settings_files };
static inline void ereaderos_kept_setting(size_t i, char out[128])
{
    snprintf(out, 128, EREADEROS_KEPT_SETTINGS "/%s", strrchr(ereaderos_settings_files[i], '/') + 1);
}

#define EREADEROS_RUN "/run/ereaderos"
#define EREADEROS_LOCKED EREADEROS_RUN "/locked" /* the PIN is asked before anything is shown */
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
/* The owner's PIN, kept as "salt:hash" in the config key "pin", never its digits. A short PIN is no secret
 * from someone holding the card (the cable gives it, and recovery is deleting that line over USB): the
 * hash only keeps the digits, which may be used elsewhere, off the card. */
static inline unsigned long long ereaderos_pin_hash(const char *salt, const char *pin)
{
    unsigned long long h = 14695981039346656037ULL;
    for (int round = 0; round < 20000; ++round) {
        for (const unsigned char *c = (const unsigned char *)salt; *c; ++c) h = (h ^ *c) * 1099511628211ULL;
        for (const unsigned char *c = (const unsigned char *)pin; *c; ++c) h = (h ^ *c) * 1099511628211ULL;
    }
    return h;
}
static inline bool ereaderos_pin_set(void) { char v[64]; return !ereaderos_config_get("pin", v, sizeof v) && strchr(v, ':'); }
static inline bool ereaderos_pin_right(const char *pin)
{
    char v[64], *colon;
    if (ereaderos_config_get("pin", v, sizeof v) || !(colon = strchr(v, ':'))) return false;
    *colon = '\0';
    return strtoull(colon + 1, nullptr, 16) == ereaderos_pin_hash(v, pin);
}
/* Night mode now: on, or within its hours when scheduled (dark=2). */
bool ereaderos_dark(void);

/* The device this runs on: its names in /dev and /sys, as data. */
enum { EREADEROS_LIGHT_MAX = 24 };
struct ereaderos_device {
    const char *compatible, *name, *panel, *touch, *touch_irq, *power_key, *cover, *light, *battery, *charger, *rtc, *udc;
    const char *wifi_driver, *wifi_host, *wifi_module, *wifi_options;
    short levels[EREADEROS_LIGHT_MAX + 1];
};
const struct ereaderos_device *ereaderos_device(void);
int ereaderos_light_get(void);
int ereaderos_light_set(int level);
int ereaderos_light_show(int level);
char ereaderos_process(pid_t pid, unsigned long long *since);
extern void (*ereaderos_warm_tick)(void);
struct ereaderos_battery { int percent, millivolts; bool charging, draining, cable; };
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

/* ereaderosd only: the current book's sleep screen, or the charging one over it, then the saved screen on
 * wake; or the screen that stays while the Kindle is off. */
enum ereaderos_rest : uint8_t { EREADEROS_REST_AWAKE, EREADEROS_REST_ASLEEP, EREADEROS_REST_CHARGING, EREADEROS_REST_EMPTY, EREADEROS_REST_OFF };
int ereaderos_sleep_screen(enum ereaderos_rest rest);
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
