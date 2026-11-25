/* SPDX-License-Identifier: GPL-3.0-or-later */
/* System updates on the A/B trial slots, from one signed file: a tar whose
 * first member is the manifest and second its Ed25519 signature. Every other
 * member is checked against the manifest as it streams to its place, and only
 * a complete, verified set is offered to U-Boot as a trial.
 *   ereaderos-update check            the newest release: BUILD VERSION BYTES
 *   ereaderos-update install [SOURCE] SOURCE is a file, an https address, or -
 *                                     for stdin; without it, the newest release
 * install prints its progress as percent lines. Exit status: 0 done, 1 failed,
 * 3 nothing newer. Owners may trust more keys, one hex line each, in
 * /mnt/us/ereaderos/update-keys; the cable already gives them root. */
#include "ereaderos.h"
#include "ereaderos-net.h"

#include <errno.h>
#include <fcntl.h>
#include <openssl/evp.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#define STORE "/mnt/us/.ereaderos/"
#define BOOT_DEVICE "/dev/mmcblk1p9"
#define BOOT_MOUNT "/tmp/ereaderos-boot"
#define BOOT_DIR BOOT_MOUNT "/root/ereaderos-boot/"
#define OWNER_KEYS "/mnt/us/ereaderos/update-keys"
#define DEFAULT_URL "https://github.com/WhiteHades/ereaderos/releases/latest/download/ereaderos-kindle-paperwhite-4.update"
static const char project_key[] = "38c1759f6d4d6d4803fb961025fca289a1e00b779e7284c4038c4d4f20ac3e0c";
enum { MANIFEST_MAX = 8192, FILES = 8 };

static int fail(const char *what)
{
    fprintf(stderr, "ereaderos-update: %s%s%s\n", what, errno ? ": " : "", errno ? strerror(errno) : "");
    return -1;
}

/* ---- source: a file, stdin or HTTPS -------------------------------------- */

static struct { int fd; struct ereaderos_http web; bool https; } source = { .fd = -1 };

static ssize_t source_read(void *out, size_t size)
{
    if (source.https) return ereaderos_http_read(&source.web, out, size);
    size_t got = 0;
    while (got < size) {
        ssize_t n = read(source.fd, (char *)out + got, size - got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        got += (size_t)n;
    }
    return (ssize_t)got;
}

static int https_open(const char *url)
{
    source.https = true;
    if (!ereaderos_https_get(&source.web, url, 0, nullptr, "ereaderos-update")) return 0;
    bool refused = !source.web.error || !strcmp(source.web.error, "the server answered no");
    if (refused) errno = 0; /* otherwise errno says why the network failed */
    return fail(refused ? "the server has no update" : source.web.error);
}

static int source_open(const char *from)
{
    if (!strcmp(from, "-")) { source.fd = STDIN_FILENO; return 0; }
    if (*from != '/') return https_open(from);
    return (source.fd = open(from, O_RDONLY | O_CLOEXEC)) < 0 ? fail(from) : 0;
}

/* ---- the manifest --------------------------------------------------------- */

static struct {
    char slot[16], version[32], device[64];
    int build, files;
    uint64_t bytes;
    struct { char name[96]; uint64_t size; char sha256[65]; } file[FILES];
} m;

/* The next member's header; its size, or -1 at the end or when malformed. */
static int64_t member(char name[101])
{
    uint8_t h[512];
    unsigned sum = 0;
    if (source_read(h, sizeof h) != sizeof h || !h[0]) return -1;
    for (int i = 0; i < 512; ++i) sum += i >= 148 && i < 156 ? ' ' : h[i];
    if (strtoul((char *)h + 148, nullptr, 8) != sum || (h[156] != '0' && h[156])) return -1;
    snprintf(name, 101, "%.100s", (char *)h);
    char size[13] = "";
    memcpy(size, h + 124, 12);
    return strtoll(size, nullptr, 8);
}

static bool small_member(const char *want, void *out, size_t max, size_t *size)
{
    char name[101], pad[512];
    int64_t n = member(name);
    if (n < 0 || (size_t)n > max || strcmp(name, want) || source_read(out, (size_t)n) != n) return false;
    *size = (size_t)n;
    size_t rest = (512 - (size_t)n % 512) % 512;
    return source_read(pad, rest) == (ssize_t)rest;
}

static bool signed_by(const char *hex, const void *text, size_t size, const uint8_t signature[64])
{
    uint8_t key[32];
    for (int i = 0; i < 32; ++i) if (sscanf(hex + 2 * i, "%2hhx", &key[i]) != 1) return false;
    EVP_PKEY *pkey = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, nullptr, key, sizeof key);
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    bool ok = pkey && ctx && EVP_DigestVerifyInit(ctx, nullptr, nullptr, nullptr, pkey) == 1 &&
              EVP_DigestVerify(ctx, signature, 64, text, size) == 1;
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(pkey);
    return ok;
}

static int manifest_read(void)
{
    char text[MANIFEST_MAX + 1], keys[2048];
    uint8_t signature[64];
    size_t size, signature_size;
    errno = 0;
    if (!small_member("manifest", text, MANIFEST_MAX, &size) ||
        !small_member("manifest.sig", signature, sizeof signature, &signature_size) || signature_size != sizeof signature)
        return fail("this is not an ereaderOS update");
    bool trusted = signed_by(project_key, text, size, signature);
    if (!trusted && ereaderos_read_file(OWNER_KEYS, keys, sizeof keys) > 0)
        for (char *line = strtok(keys, "\n"); line && !trusted; line = strtok(nullptr, "\n"))
            trusted = strlen(line) >= 64 && signed_by(line, text, size, signature);
    errno = 0;
    if (!trusted) return fail("the signature is not from a trusted key");
    text[size] = '\0';
    for (char *line = strtok(text, "\n"); line; line = strtok(nullptr, "\n")) {
        typeof(&m.file[0]) f = &m.file[m.files < FILES ? m.files : FILES - 1];
        if (sscanf(line, "slot %15s", m.slot) == 1 || sscanf(line, "version %31s", m.version) == 1 ||
            sscanf(line, "device %63s", m.device) == 1) continue;
        if (sscanf(line, "file %64s %llu %95s", f->sha256, (unsigned long long *)&f->size, f->name) == 3 &&
            !strchr(f->name, '/') && f->name[0] != '.' && m.files < FILES) { m.bytes += f->size; ++m.files; }
    }
    if (strncmp(m.slot, "eos", 3) || (m.build = atoi(m.slot + 3)) <= 0 || m.files != 5) return fail("the manifest is incomplete");
    if (strcmp(m.device, ereaderos_device()->compatible)) return fail("this update is for another device");
    return 0;
}

/* The build this system runs, from its os-release. */
static int running_build(void)
{
    char text[512];
    const char *found = ereaderos_read_file("/etc/os-release", text, sizeof text) > 0 ? strstr(text, "BUILD_ID=eos") : nullptr;
    return found ? atoi(found + 12) : 0;
}

/* ---- install ---------------------------------------------------------------- */

/* Streams one member into `path`, checked; progress counts all the bytes. */
static int write_member(int i, const char *path)
{
    static uint64_t done;
    static int shown = -1;
    static char buffer[65536];
    char name[101], hex[65];
    unsigned char digest[32];
    int64_t size = member(name);
    if (size < 0 || (uint64_t)size != m.file[i].size || strcmp(name, m.file[i].name)) return fail("the update is incomplete");
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return fail(path);
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr);
    for (int64_t left = size; left > 0;) {
        ssize_t n = source_read(buffer, left < (int64_t)sizeof buffer ? (size_t)left : sizeof buffer);
        if (n <= 0 || write(fd, buffer, (size_t)n) != n) { close(fd); EVP_MD_CTX_free(ctx); return fail("the update is incomplete"); }
        EVP_DigestUpdate(ctx, buffer, (size_t)n);
        left -= n;
        done += (uint64_t)n;
        int percent = (int)(done * 100 / m.bytes);
        if (percent != shown) { printf("%d\n", shown = percent); fflush(stdout); }
    }
    size_t rest = (512 - (size_t)size % 512) % 512;
    bool ok = source_read(buffer, rest) == (ssize_t)rest && !fsync(fd);
    ok = !close(fd) && ok;
    EVP_DigestFinal_ex(ctx, digest, nullptr);
    EVP_MD_CTX_free(ctx);
    for (int k = 0; k < 32; ++k) sprintf(hex + 2 * k, "%02x", digest[k]);
    errno = 0;
    return ok && !strcmp(hex, m.file[i].sha256) ? 0 : fail("a file does not match its checksum");
}

/* Removes the entries of `dir` that start with `prefix`, but not `keep`. */
static void remove_others(const char *dir, const char *prefix, const char *keep)
{
    DIR *d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d));) {
        if (e->d_name[0] == '.' || strncmp(e->d_name, prefix, strlen(prefix)) || !strcmp(e->d_name, keep)) continue;
        char path[512];
        snprintf(path, sizeof path, "%s/%.255s", dir, e->d_name);
        if (remove(path) && errno == ENOTEMPTY) { remove_others(path, "", ""); (void)remove(path); }
    }
    if (d) closedir(d);
}

static int install(bool newest)
{
    char previous[64] = "", load[256], root[256] = "", path[256], part[256];
    if (newest && m.build <= running_build()) return 3;
    errno = 0;
    if (ereaderos_boot_env_get("bootcmd", load, sizeof load) || sscanf(load, "run %63s", previous) != 1 || load[4 + strlen(previous)])
        return fail("another update is being tried; restart first");
    if (!strcmp(previous, m.slot)) return 3;
    struct ereaderos_battery battery;
    if (ereaderos_battery(&battery) && battery.draining && battery.percent < 20) return fail("charge the battery to 20% first");
    char line[1024];
    if (ereaderos_read_file("/proc/cmdline", line, sizeof line) <= 0 || !strstr(line, "ereaderos.root=") ||
        sscanf(strstr(line, "ereaderos.root="), "ereaderos.root=%255s", root) != 1) return fail("the running system is unknown");

    /* Room: only the running system and its start files stay, as the fallback. */
    remove_others(STORE, "system-", root);
    struct statvfs fs;
    if (statvfs(STORE, &fs) || (uint64_t)fs.f_bavail * fs.f_frsize < m.file[0].size + (16U << 20)) return fail("not enough free space");
    (void)mkdir(BOOT_MOUNT, 0700);
    if (mount(BOOT_DEVICE, BOOT_MOUNT, "ext4", MS_NOSUID | MS_NODEV | MS_NOEXEC, nullptr) && errno != EBUSY) return fail("start partition");
    remove_others(BOOT_DIR, "", previous);
    snprintf(path, sizeof path, BOOT_DIR "%s", m.slot);
    (void)mkdir(path, 0755);

    int result = -1;
    char env[4096] = "";
    snprintf(part, sizeof part, STORE "%s.part", m.file[0].name);
    if (strncmp(m.file[0].name, "system-", 7) || write_member(0, part)) goto done;
    for (int i = 1; i < m.files - 1; ++i) {
        snprintf(path, sizeof path, BOOT_DIR "%s/%s", m.slot, m.file[i].name);
        if (write_member(i, path)) goto done;
    }
    if (write_member(m.files - 1, EREADEROS_RUN "/update.env") ||
        ereaderos_read_file(EREADEROS_RUN "/update.env", env, sizeof env - 512) <= 0) goto done;
    snprintf(path, sizeof path, STORE "%s", m.file[0].name);
    if (rename(part, path)) { fail("rename"); goto done; }
    sync();

    /* Variables of slots no longer on the device go; the trial boots once. */
    char saved[8192], *names = saved;
    size_t used = strlen(env), n = strlen(previous), k = strlen(m.slot);
    if (ereaderos_boot_env_read(saved, sizeof saved) < 0) { fail("start settings"); goto done; }
    for (char *entry; (entry = strsep(&names, "\n"));)
        if (!strncmp(entry, "eos", 3) && (strncmp(entry, previous, n) || (entry[n] != '_' && entry[n] != '=')) &&
            (strncmp(entry, m.slot, k) || (entry[k] != '_' && entry[k] != '=')))
            used += (size_t)snprintf(env + used, sizeof env - used, "%.*s=\n", (int)strcspn(entry, "="), entry);
    if (used < sizeof env) used += (size_t)snprintf(env + used, sizeof env - used,
        "ereaderos_back=setenv bootcmd run %s\nereaderos_trying=%s\nbootcmd=run ereaderos_back savefallback %s_try\n", previous, m.slot, m.slot);
    if (used >= sizeof env || ereaderos_boot_env_update(env, false)) { fail("start settings"); goto done; }
    result = 0;
done:
    (void)unlink(part);
    (void)unlink(EREADEROS_RUN "/update.env");
    sync();
    (void)umount(BOOT_MOUNT);
    return result;
}

int ereaderos_discover(int argc, char **argv), ereaderos_gray(int argc, char **argv);
int main(int argc, char **argv)
{
    const char *self = strrchr(argv[0], '/') ? strrchr(argv[0], '/') + 1 : argv[0];
    if (!strcmp(self, "ereaderos-discover")) return ereaderos_discover(argc, argv); /* one program holds OpenSSL */
    if (!strcmp(self, "ereaderos-gray")) return ereaderos_gray(argc, argv); /* and the picture decoder */
    char url[512];
    if (ereaderos_config_get("update_url", url, sizeof url)) snprintf(url, sizeof url, "%s", DEFAULT_URL);
    bool check = argc == 2 && !strcmp(argv[1], "check"), newest = argc == 2;
    if (!check && (argc < 2 || argc > 3 || strcmp(argv[1], "install"))) { fputs("usage: ereaderos-update check | install [FILE|URL|-]\n", stderr); return 2; }
    if (source_open(argc == 3 ? argv[2] : url) || manifest_read()) return 1;
    if (check) {
        if (m.build <= running_build()) return 3;
        printf("%d %s %llu\n", m.build, m.version, (unsigned long long)m.bytes);
        return 0;
    }
    int result = install(newest);
    return result < 0 ? 1 : result;
}
