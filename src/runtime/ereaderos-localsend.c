/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ereaderos-localsend: the Kindle receives files from LocalSend on every local
 * network it is on (the USB cable, Wi-Fi), LocalSend protocol v2 over HTTP
 * (https://github.com/localsend/protocol). One epoll loop: multicast discovery,
 * a netlink watch that joins new interfaces as they appear, and an HTTP server
 * that writes each file straight into the library, then renames it into place. */
#include "ereaderos.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/inotify.h>
#include <sys/timerfd.h>
#include <sys/syscall.h>
#include <linux/fs.h> /* RENAME_NOREPLACE */
#include <unistd.h>

#ifndef INBOX
#define INBOX "/mnt/us/documents"
#endif
constexpr uint16_t PORT = 53317;
constexpr int CONNS = 16, FILES = 64, LINKS = 8;
constexpr size_t HEAD_MAX = 8192, JSON_MAX = 1 << 20, IO = 1 << 16;
constexpr uint64_t IDLE_MS = 60000;

static char alias[64], fingerprint[33];
static int udp = -1, tcp = -1, epfd = -1, asked = -1, ask_timer = -1;
static bool accepting = true;
static in_addr_t usb_address;
/* A transfer from another network waits for the owner's answer on the Kindle:
 * this file names the sender and the files, and Home writes the answer. */
#define ASK EREADEROS_RUN "/localsend-ask"
#define ANSWER EREADEROS_RUN "/localsend-answer"
static struct conn *waiting;
static unsigned question; /* each question's number: an answer counts only for the question it answers; it starts at random,
                           * so a question after a restart never takes the number of one asked before it */
static int links[LINKS], link_count;

struct file { char id[96], token[17], name[256]; int64_t size, done; bool saved; };
static struct { char id[17]; struct file files[FILES]; int count, left; uint64_t touched_ms; } session;

enum stage : uint8_t { HEAD, BODY };
struct conn {
    int fd, out;
    enum stage stage;
    bool chunked;
    int64_t left;               /* body bytes, or bytes in this chunk; -1 reads a chunk size */
    struct file *target;
    char method[8], path[512], temp[320];
    size_t len;                 /* head bytes, or the partial chunk-size line */
    char buf[HEAD_MAX];
    char *json;
    size_t json_len;
};
static struct conn conns[CONNS];

static void hex(char *out, size_t bytes)
{
    uint8_t raw[32];
    ereaderos_random(raw, bytes);
    for (size_t i = 0; i < bytes; ++i) sprintf(out + 2 * i, "%02x", raw[i]);
}

static int info(char *out, size_t size, bool announce)
{
    return snprintf(out, size, "{\"alias\":\"%s\",\"version\":\"2.1\",\"deviceModel\":\"Kindle Paperwhite\","
        "\"deviceType\":\"mobile\",\"fingerprint\":\"%s\",\"port\":%u,\"protocol\":\"http\","
        "\"download\":false,\"announce\":%s}", alias, fingerprint, PORT, announce ? "true" : "false");
}

/* ---- discovery ------------------------------------------------------------ */

static void announce(bool first)
{
    char msg[512];
    int n = info(msg, sizeof msg, first);
    struct sockaddr_in group = { .sin_family = AF_INET, .sin_port = htons(PORT), .sin_addr.s_addr = inet_addr("224.0.0.167") };
    for (int i = 0; i < link_count; ++i) {
        struct ip_mreqn via = { .imr_ifindex = links[i] };
        if (!setsockopt(udp, IPPROTO_IP, IP_MULTICAST_IF, &via, sizeof via))
            (void)sendto(udp, msg, (size_t)n, 0, (struct sockaddr *)&group, sizeof group);
    }
}

/* Joins the group on every IPv4 interface not yet joined, then announces. */
static void join_links(void)
{
    struct ifaddrs *all, *a;
    bool added = false;
    if (getifaddrs(&all)) return;
    for (a = all; a; a = a->ifa_next) {
        if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET || (a->ifa_flags & IFF_LOOPBACK) || !(a->ifa_flags & IFF_UP)) continue;
        int index = (int)if_nametoindex(a->ifa_name), i = 0;
        while (i < link_count && links[i] != index) ++i;
        if (i < link_count || link_count == LINKS) continue;
        struct ip_mreqn join = { .imr_multiaddr.s_addr = inet_addr("224.0.0.167"), .imr_ifindex = index };
        /* The kernel keeps a membership while its interface lives. */
        if (!setsockopt(udp, IPPROTO_IP, IP_ADD_MEMBERSHIP, &join, sizeof join) || errno == EADDRINUSE)
            links[link_count++] = index, added = true;
    }
    freeifaddrs(all);
    if (added) announce(true);
}

static void forget_links(void)
{
    link_count = 0;
    join_links();
}

/* ---- JSON: just enough for the LocalSend messages ------------------------- */

static const char *ws(const char *p, const char *end)
{
    while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) ++p;
    return p;
}

/* A string at p into out (UTF-8, escapes decoded); returns the byte after it. */
static const char *string(const char *p, const char *end, char *out, size_t size)
{
    size_t n = 0;
    if (p >= end || *p++ != '"') return nullptr;
    while (p < end && *p != '"') {
        unsigned c = (unsigned char)*p++;
        if (c == '\\' && p < end) {
            c = (unsigned char)*p++;
            if (c == 'u' && end - p >= 4) {
                char digits[5] = { p[0], p[1], p[2], p[3] };
                c = (unsigned)strtoul(digits, nullptr, 16);
                p += 4;
                if (c >= 0x80 && n + 3 < size) {
                    if (c < 0x800) out[n++] = (char)(0xc0 | c >> 6);
                    else out[n++] = (char)(0xe0 | c >> 12), out[n++] = (char)(0x80 | (c >> 6 & 63));
                    c = 0x80 | (c & 63);
                }
            } else c = c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c == 'b' ? '\b' : c == 'f' ? '\f' : c;
        }
        if (out && n + 1 < size) out[n++] = (char)c;
    }
    if (out) out[n] = '\0';
    return p < end ? p + 1 : nullptr;
}

static const char *skip(const char *p, const char *end)
{
    p = ws(p, end);
    if (p >= end) return nullptr;
    if (*p == '"') return string(p, end, nullptr, 0);
    if (*p != '{' && *p != '[') {
        while (p < end && !strchr(",}] \n\r\t", *p)) ++p;
        return p;
    }
    char close = *p == '{' ? '}' : ']';
    for (p = ws(p + 1, end); p && p < end && *p != close; p = ws(p, end)) {
        if (close == '}') { p = string(p, end, nullptr, 0); if (!p || *(p = ws(p, end)) != ':') return nullptr; ++p; }
        if (!(p = skip(p, end))) return nullptr;
        p = ws(p, end);
        if (p < end && *p == ',') ++p;
    }
    return p && p < end ? p + 1 : nullptr;
}

/* Calls each(key, value, end) for every member of the object at p. */
static bool members(const char *p, const char *end, void *ctx,
                    void (*each)(void *ctx, const char *key, const char *value, const char *end))
{
    char key[96];
    p = ws(p, end);
    if (p >= end || *p != '{') return false;
    for (p = ws(p + 1, end); p < end && *p != '}'; p = ws(p, end)) {
        if (!(p = string(p, end, key, sizeof key)) || *(p = ws(p, end)) != ':') return false;
        const char *value = ws(p + 1, end), *next = skip(value, end);
        if (!next) return false;
        each(ctx, key, value, end);
        p = ws(next, end);
        if (p < end && *p == ',') ++p;
    }
    return p < end;
}

static void file_field(void *ctx, const char *key, const char *value, const char *end)
{
    struct file *f = ctx;
    if (!strcmp(key, "id")) string(value, end, f->id, sizeof f->id);
    else if (!strcmp(key, "fileName")) string(value, end, f->name, sizeof f->name);
    else if (!strcmp(key, "size")) f->size = strtoll(value, nullptr, 10);
}

static void file_entry(void *, const char *, const char *value, const char *end)
{
    if (session.count == FILES) return;
    struct file *f = &session.files[session.count];
    *f = (struct file){ .size = -1 };
    if (members(value, end, f, file_field) && *f->id && *f->name && f->size >= 0) ++session.count;
}

struct request { bool parsed; char alias[64]; };

static void info_field(void *ctx, const char *key, const char *value, const char *end)
{
    if (!strcmp(key, "alias")) (void)string(value, end, ctx, 64);
}

static void top_field(void *ctx, const char *key, const char *value, const char *end)
{
    struct request *r = ctx;
    if (!strcmp(key, "files")) r->parsed = members(value, end, nullptr, file_entry);
    else if (!strcmp(key, "info")) (void)members(value, end, r->alias, info_field);
}

static void peer_field(void *ctx, const char *key, const char *value, const char *end)
{
    int *flags = ctx;
    char text[40];
    if (!strcmp(key, "announce")) flags[0] = !strncmp(value, "true", 4);
    else if (!strcmp(key, "fingerprint") && string(value, end, text, sizeof text)) flags[1] = !strcmp(text, fingerprint);
}

/* ---- files ------------------------------------------------------------------ */

/* The file name only: no folders, no hidden names, no control characters. */
static void clean(char *name)
{
    char *base = name;
    for (char *p = name; *p; ++p) if (*p == '/' || *p == '\\') base = p + 1;
    size_t n = 0;
    for (char *p = base; *p; ++p) if ((unsigned char)*p >= 32 && *p != 127) name[n++] = *p;
    name[n] = '\0';
    while (*name == '.' || *name == ' ') memmove(name, name + 1, strlen(name));
    if (!*name) strcpy(name, "received");
}

/* INBOX/name for the first try, "name (2).ext" and up after. */
static void named(const char *name, int i, char out[512])
{
    const char *dot = strrchr(name, '.');
    int stem = dot && dot != name ? (int)(dot - name) : (int)strlen(name);
    const char *ext = dot && dot != name ? dot : "";
    if (i == 1) { snprintf(out, 512, INBOX "/%s", name); return; }
    /* The number fits in FAT's 255 bytes: the stem gives way, cut between whole UTF-8 characters. */
    int room = 255 - (int)strlen(ext) - snprintf(nullptr, 0, " (%d)", i);
    if (stem > room) for (stem = room > 0 ? room : 0; stem && ((unsigned char)name[stem] & 0xc0) == 0x80; --stem) {}
    snprintf(out, 512, INBOX "/%.*s (%d)%s", stem, name, i, ext);
}

/* The file goes in under a free name in one step that fails on a taken one, even one taken a moment
 * before (a copy over USB): it never replaces a book. */
static bool finish(struct conn *c)
{
    char final[512];
    struct file *f = c->target;
    if (c->out >= 0) { (void)fdatasync(c->out); close(c->out); c->out = -1; }
    int moved = -1;
    for (int i = 1; moved && i < 1000; ++i) {
        named(f->name, i, final);
        moved = (int)syscall(SYS_renameat2, AT_FDCWD, c->temp, AT_FDCWD, final, RENAME_NOREPLACE);
        if (moved && errno != EEXIST) break;
    }
    if (!moved) { f->saved = true; if (--session.left == 0) session.id[0] = '\0'; }
    else unlink(c->temp);
    *c->temp = '\0';
    return !moved;
}

/* ---- HTTP ------------------------------------------------------------------- */

static void reply(struct conn *c, int status, const char *body)
{
    char head[256];
    size_t length = body ? strlen(body) : 0;
    const char *reason = status == 200 ? "OK" : status == 204 ? "No Content" : status == 400 ? "Bad Request"
        : status == 403 ? "Forbidden" : status == 404 ? "Not Found" : status == 409 ? "Conflict" : "Error";
    int n = snprintf(head, sizeof head, "HTTP/1.1 %d %s\r\nContent-Type: application/json\r\n"
                     "Content-Length: %zu\r\nConnection: close\r\n\r\n", status, reason, length);
    /* A sender may already have closed; that must not raise SIGPIPE. */
    (void)send(c->fd, head, (size_t)n, MSG_NOSIGNAL);
    if (length) (void)send(c->fd, body, length, MSG_NOSIGNAL);
}

static void drop(struct conn *c)
{
    /* Unread input at close turns FIN into RST, which can discard the reply;
     * send FIN first and drain what already arrived (a chunked body's CRLF). */
    char sink[512];
    shutdown(c->fd, SHUT_WR);
    while (read(c->fd, sink, sizeof sink) > 0) {}
    epoll_ctl(epfd, EPOLL_CTL_DEL, c->fd, nullptr);
    close(c->fd);
    if (c->out >= 0) close(c->out);
    if (*c->temp) unlink(c->temp);
    free(c->json);
    if (waiting == c) { waiting = nullptr; (void)unlink(ASK); session.id[0] = '\0'; }
    *c = (struct conn){ .fd = -1, .out = -1 };
    /* A slot is free again: take the next queued connection. */
    if (!accepting) accepting = !epoll_ctl(epfd, EPOLL_CTL_MOD, tcp, &(struct epoll_event){ .events = EPOLLIN, .data.u32 = CONNS });
}

static const char *query(const char *path, const char *key, char *out, size_t size)
{
    size_t k = strlen(key);
    for (const char *p = strchr(path, '?'); p; p = strchr(p + 1, '&'))
        if (!strncmp(p + 1, key, k) && p[1 + k] == '=') {
            size_t n = strcspn(p + 2 + k, "&");
            if (n >= size) n = size - 1;
            memcpy(out, p + 2 + k, n);
            out[n] = '\0';
            return out;
        }
    return nullptr;
}

static bool route(const struct conn *c, const char *name)
{
    size_t n = strlen(name);
    return !strncmp(c->path, "/api/localsend/v2/", 18) && !strncmp(c->path + 18, name, n) &&
           (c->path[18 + n] == '\0' || c->path[18 + n] == '?');
}

/* The session's tokens: the sender may now upload its files. */
static void grant(struct conn *c)
{
    char out[4096];
    hex(session.id, 8);
    session.left = session.count;
    session.touched_ms = ereaderos_now_ms();
    size_t n = (size_t)snprintf(out, sizeof out, "{\"sessionId\":\"%s\",\"files\":{", session.id);
    for (int i = 0; i < session.count && n < sizeof out - 160; ++i) {
        struct file *f = &session.files[i];
        hex(f->token, 8);
        n += (size_t)snprintf(out + n, sizeof out - n, "%s\"%s\":\"%s\"", i ? "," : "", f->id, f->token);
    }
    snprintf(out + n, sizeof out - n, "}}");
    reply(c, 200, out);
}

/* The cable is the owner's own link; any other network is asked about first. */
static bool from_cable(struct conn *c)
{
    struct sockaddr_in local;
    socklen_t length = sizeof local;
    return !getsockname(c->fd, (struct sockaddr *)&local, &length) && local.sin_addr.s_addr == usb_address;
}

static void ask(struct conn *c, const char *sender)
{
    char text[1024], tmp[] = ASK ".new";
    int n = snprintf(text, sizeof text, "%u\n%s\n%d\n", ++question, *sender ? sender : "A device", session.count);
    for (int i = 0; i < session.count && i < 3 && n < (int)sizeof text; ++i)
        n += snprintf(text + n, sizeof text - (size_t)n, "%s\n", session.files[i].name);
    (void)unlink(ANSWER);
    if (ereaderos_write_file(tmp, text) || rename(tmp, ASK)) { reply(c, 403, nullptr); drop(c); return; }
    waiting = c;
    session.id[0] = '-'; /* busy: one question at a time */
    session.touched_ms = ereaderos_now_ms();
    (void)timerfd_settime(ask_timer, 0, &(struct itimerspec){ .it_value = { IDLE_MS / 1000, 0 } }, nullptr);
}

/* The owner answered, or a minute passed without an answer. */
static void answered(bool yes)
{
    struct conn *c = waiting;
    waiting = nullptr;
    (void)unlink(ASK);
    (void)unlink(ANSWER);
    (void)timerfd_settime(ask_timer, 0, &(struct itimerspec){}, nullptr);
    session.id[0] = '\0';
    if (!c) return;
    if (yes) grant(c); else reply(c, 403, nullptr);
    drop(c);
}

/* A complete JSON request: register, info, prepare-upload or cancel. Returns
 * false while the request waits for the owner's answer. */
static bool respond(struct conn *c)
{
    char out[4096], id[32];
    const char *end = c->json ? c->json + c->json_len : nullptr;
    if (route(c, "register") || route(c, "info") || !strncmp(c->path, "/api/localsend/v1/info", 22)) {
        info(out, sizeof out, false);
        reply(c, 200, out);
        return true;
    }
    if (route(c, "cancel")) {
        if (query(c->path, "sessionId", id, sizeof id) && !strcmp(id, session.id)) session.id[0] = '\0';
        reply(c, 200, nullptr);
        return true;
    }
    if (!route(c, "prepare-upload")) { reply(c, 404, nullptr); return true; }
    if (*session.id && ereaderos_now_ms() - session.touched_ms < IDLE_MS) { reply(c, 409, nullptr); return true; }
    struct request r = {};
    session.count = 0;
    if (!c->json || !members(c->json, end, &r, top_field) || !r.parsed) { reply(c, 400, nullptr); return true; }
    if (!session.count) { reply(c, 204, nullptr); return true; }
    int64_t total = 0;
    for (int i = 0; i < session.count; ++i) total += session.files[i].size, clean(session.files[i].name);
    struct statvfs fs;
    if (statvfs(INBOX, &fs) || (int64_t)fs.f_bavail * (int64_t)fs.f_frsize < total + (16 << 20)) { reply(c, 403, nullptr); return true; }
    if (!from_cable(c)) { ask(c, r.alias); return false; }
    grant(c);
    return true;
}

/* The upload target, opened before the body arrives. */
static bool open_upload(struct conn *c)
{
    char id[32], file[96], token[24];
    if (!query(c->path, "sessionId", id, sizeof id) || strcmp(id, session.id) ||
        !query(c->path, "fileId", file, sizeof file) || !query(c->path, "token", token, sizeof token)) return false;
    for (int i = 0; i < session.count; ++i) {
        struct file *f = &session.files[i];
        if (strcmp(f->id, file) || strcmp(f->token, token) || f->saved) continue;
        snprintf(c->temp, sizeof c->temp, INBOX "/.localsend-%s.part", f->token);
        c->out = open(c->temp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        c->target = f;
        f->done = 0;
        return c->out >= 0;
    }
    return false;
}

/* Body payload bytes, after any chunk framing. */
static bool consume(struct conn *c, const char *data, size_t n)
{
    session.touched_ms = ereaderos_now_ms();
    if (c->out >= 0) {
        if (write(c->out, data, n) != (ssize_t)n) return false;
        c->target->done += (int64_t)n;
        return c->target->done <= c->target->size;
    }
    if (c->json_len + n > JSON_MAX) return false;
    char *grown = realloc(c->json, c->json_len + n + 1);
    if (!grown) return false;
    c->json = grown;
    memcpy(c->json + c->json_len, data, n);
    c->json[c->json_len += n] = '\0';
    return true;
}

/* Feeds raw body bytes; returns 1 when the body is complete, -1 on an error. */
static int body(struct conn *c, const char *data, size_t n)
{
    while (n) {
        if (!c->chunked || c->left > 0) {
            size_t take = c->left >= 0 && (int64_t)n > c->left ? (size_t)c->left : n;
            if (!consume(c, data, take)) return -1;
            data += take, n -= take;
            if (c->left >= 0) c->left -= (int64_t)take;
            if (!c->chunked && c->left == 0) return 1;
            if (c->chunked && c->left == 0) c->left = -2;     /* the CRLF after a chunk */
            continue;
        }
        if (c->left == -2) {                                  /* skip "\r\n" */
            if (*data == '\n') c->left = -1;
            ++data, --n;
            continue;
        }
        char ch = *data++;                                    /* a chunk-size line */
        --n;
        if (ch != '\n') { if (c->len < 32) c->buf[c->len++] = ch; continue; }
        c->buf[c->len] = '\0';
        c->len = 0;
        c->left = (int64_t)strtoll(c->buf, nullptr, 16);
        if (c->left == 0) return 1;
    }
    return !c->chunked && c->left == 0 ? 1 : 0;
}

static void complete(struct conn *c)
{
    if (c->out >= 0) {
        bool whole = c->target->done == c->target->size;
        reply(c, !whole ? 400 : finish(c) ? 200 : 500, nullptr); /* done only once the file is in under its name */
    } else if (!respond(c)) return;
    drop(c);
}

/* Parses the request head; the rest of the buffer is body. */
static void head(struct conn *c)
{
    char *end = memmem(c->buf, c->len, "\r\n\r\n", 4);
    if (!end) { if (c->len == HEAD_MAX) { reply(c, 400, nullptr); drop(c); } return; }
    *end = '\0';
    if (sscanf(c->buf, "%7s %511s", c->method, c->path) != 2) { reply(c, 400, nullptr); { drop(c); return; } }
    c->left = 0;
    for (char *line = strstr(c->buf, "\r\n"); line; line = strstr(line + 2, "\r\n")) {
        if (!strncasecmp(line + 2, "Content-Length:", 15)) c->left = strtoll(line + 17, nullptr, 10);
        else if (!strncasecmp(line + 2, "Transfer-Encoding:", 18) && strstr(line + 20, "chunked")) c->chunked = true;
    }
    if (c->chunked) c->left = -1;
    size_t rest = c->len - (size_t)(end + 4 - c->buf);
    char spill[HEAD_MAX];
    memcpy(spill, end + 4, rest);
    c->stage = BODY;
    c->len = 0;
    if (route(c, "upload")) {
        if (!open_upload(c)) { reply(c, 403, nullptr); { drop(c); return; } }
    }
    if (!c->chunked && c->left == 0) { complete(c); return; }
    int done = rest ? body(c, spill, rest) : 0;
    if (done < 0) { reply(c, 400, nullptr); { drop(c); return; } }
    if (done > 0) complete(c);
}

static void readable(struct conn *c)
{
    static char data[IO];
    for (;;) {
        if (c->stage == HEAD) {
            ssize_t n = read(c->fd, c->buf + c->len, HEAD_MAX - c->len);
            if (n <= 0) { if (n < 0 && errno == EAGAIN) return; { drop(c); return; } }
            c->len += (size_t)n;
            head(c);
            if (c->fd < 0 || c->stage == HEAD) return;
            continue;
        }
        ssize_t n = read(c->fd, data, sizeof data);
        if (n <= 0) { if (n < 0 && errno == EAGAIN) return; { drop(c); return; } }
        int done = body(c, data, (size_t)n);
        if (done < 0) { reply(c, 400, nullptr); { drop(c); return; } }
        if (done > 0) { complete(c); return; }
    }
}

int ereaderos_localsend_main(int, char **)
{
    uint64_t id = ereaderos_device_id();
    snprintf(fingerprint, sizeof fingerprint, "%016llx%016llx", (unsigned long long)id,
             (unsigned long long)(id * 0x9e3779b97f4a7c15ULL));
    if (ereaderos_config_get("device_name", alias, sizeof alias))
        snprintf(alias, sizeof alias, "Kindle %04X", (unsigned)(id & 0xffff));
    mkdir(INBOX, 0755);
    char usb[24];
    snprintf(usb, sizeof usb, EREADEROS_USB_NET "%u.2", (unsigned)(id >> 32 & 0xff));
    usb_address = inet_addr(usb);
    (void)unlink(ASK);
    ereaderos_random(&question, sizeof question);
    asked = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    ask_timer = timerfd_create(CLOCK_BOOTTIME, TFD_NONBLOCK | TFD_CLOEXEC);
    for (int i = 0; i < CONNS; ++i) conns[i] = (struct conn){ .fd = -1, .out = -1 };
    int one = 1;
    tcp = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    udp = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    int nl = socket(AF_NETLINK, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC, NETLINK_ROUTE);
    struct sockaddr_in any = { .sin_family = AF_INET, .sin_port = htons(PORT) };
    struct sockaddr_nl groups = { .nl_family = AF_NETLINK, .nl_groups = RTMGRP_IPV4_IFADDR | RTMGRP_LINK };
    epfd = epoll_create1(EPOLL_CLOEXEC);
    setsockopt(tcp, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    setsockopt(udp, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (tcp < 0 || udp < 0 || nl < 0 || epfd < 0 || bind(tcp, (struct sockaddr *)&any, sizeof any) ||
        listen(tcp, 16) || bind(udp, (struct sockaddr *)&any, sizeof any) ||
        bind(nl, (struct sockaddr *)&groups, sizeof groups)) { perror("ereaderos-localsend"); return 1; }
    epoll_ctl(epfd, EPOLL_CTL_ADD, tcp, &(struct epoll_event){ .events = EPOLLIN, .data.u32 = CONNS });
    epoll_ctl(epfd, EPOLL_CTL_ADD, udp, &(struct epoll_event){ .events = EPOLLIN, .data.u32 = CONNS + 1 });
    epoll_ctl(epfd, EPOLL_CTL_ADD, nl, &(struct epoll_event){ .events = EPOLLIN, .data.u32 = CONNS + 2 });
    (void)inotify_add_watch(asked, EREADEROS_RUN, IN_CLOSE_WRITE | IN_MOVED_TO);
    epoll_ctl(epfd, EPOLL_CTL_ADD, asked, &(struct epoll_event){ .events = EPOLLIN, .data.u32 = CONNS + 3 });
    epoll_ctl(epfd, EPOLL_CTL_ADD, ask_timer, &(struct epoll_event){ .events = EPOLLIN, .data.u32 = CONNS + 4 });
    join_links();
    for (;;) {
        struct epoll_event events[16];
        int n = epoll_wait(epfd, events, 16, -1);
        for (int i = 0; i < n; ++i) {
            uint32_t tag = events[i].data.u32;
            if (tag < CONNS) { readable(&conns[tag]); continue; }
            if (tag == CONNS) {
                /* With every slot busy, connections wait in the kernel backlog. */
                for (;;) {
                    int slot = 0;
                    while (slot < CONNS && conns[slot].fd >= 0) ++slot;
                    if (slot == CONNS) {
                        accepting = !!epoll_ctl(epfd, EPOLL_CTL_MOD, tcp, &(struct epoll_event){ .data.u32 = CONNS });
                        break;
                    }
                    int fd = accept4(tcp, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
                    if (fd < 0) break;
                    conns[slot] = (struct conn){ .fd = fd, .out = -1 };
                    epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &(struct epoll_event){ .events = EPOLLIN, .data.u32 = (uint32_t)slot });
                }
            } else if (tag == CONNS + 1) {
                char msg[2048];
                ssize_t got;
                while ((got = recv(udp, msg, sizeof msg - 1, 0)) > 0) {
                    msg[got] = '\0';
                    int flags[2] = {};
                    if (members(msg, msg + got, flags, peer_field) && flags[0] && !flags[1]) announce(false);
                }
            } else if (tag == CONNS + 3) {
                alignas(struct inotify_event) char events_buf[1024];
                bool answer = false;
                for (ssize_t got; (got = read(asked, events_buf, sizeof events_buf)) > 0;)
                    for (char *e = events_buf; e < events_buf + got; e += sizeof(struct inotify_event) + ((struct inotify_event *)e)->len)
                        answer |= !strcmp(((struct inotify_event *)e)->name, "localsend-answer");
                char said[32] = "", word[4] = "";
                unsigned to = 0;
                if (answer && waiting && ereaderos_read_file(ANSWER, said, sizeof said) > 0 && sscanf(said, "%3s %u", word, &to) == 2 && to == question)
                    answered(!strcmp(word, "yes")); /* an answer to an older question, or none, waits for the timer */
            } else if (tag == CONNS + 4) {
                uint64_t expired;
                (void)!read(ask_timer, &expired, sizeof expired);
                answered(false);
            } else {
                char msg[4096];
                bool changed = false;
                while (recv(nl, msg, sizeof msg, 0) > 0) changed = true;
                if (changed) forget_links();
            }
        }
    }
}
