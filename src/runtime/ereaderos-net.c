/* SPDX-License-Identifier: GPL-3.0-or-later */
/* HTTPS for updates and for books, on OpenSSL, which only the programs that need it load. */
#include "ereaderos-net.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <netdb.h>
#include <openssl/ssl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static int fail(struct ereaderos_http *h, const char *what) { int saved = errno; h->error = what; ereaderos_http_close(h); errno = saved; return -1; }

void ereaderos_http_close(struct ereaderos_http *h)
{
    if (h->ssl) SSL_free(h->ssl), h->ssl = nullptr;
    if (h->fd >= 0) close(h->fd), h->fd = -1;
}

ssize_t ereaderos_http_read(struct ereaderos_http *h, void *out, size_t size)
{
    size_t got = 0;
    while (got < size) {
        int n = SSL_read(h->ssl, (char *)out + got, (int)(size - got));
        if (n <= 0) { h->broken = SSL_get_error(h->ssl, n) != SSL_ERROR_ZERO_RETURN; break; }
        got += (size_t)n;
    }
    return (ssize_t)got;
}

/* A header's value: the name at a line's start, its colon, then any spaces or tabs (RFC 9112 allows none). */
static char *field(char *head, const char *name)
{
    size_t n = strlen(name);
    for (char *line = strstr(head, "\r\n"); line; line = strstr(line + 2, "\r\n"))
        if (!strncasecmp(line + 2, name, n) && line[2 + n] == ':') {
            char *value = line + 3 + n;
            while (*value == ' ' || *value == '\t') ++value;
            return value;
        }
    return nullptr;
}

/* Every address the name has, each started a quarter second after the last while those before keep
 * trying (RFC 8305): the first to connect wins, so a dead route, IPv6 or IPv4, never costs the whole wait. */
static int dial(const struct addrinfo *a)
{
    struct pollfd p[8];
    int n = 0, won = -1;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    long long end = now.tv_sec * 1000LL + now.tv_nsec / 1000000 + 20000, left = 20000;
    for (; won < 0 && (a || n) && left > 0; clock_gettime(CLOCK_MONOTONIC, &now), left = end - now.tv_sec * 1000LL - now.tv_nsec / 1000000) {
        if (a && n < 8) {
            int fd = socket(a->ai_family, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
            if (fd >= 0 && (!connect(fd, a->ai_addr, a->ai_addrlen) || errno == EINPROGRESS)) p[n++] = (struct pollfd){ fd, POLLOUT, 0 };
            else if (fd >= 0) close(fd);
            a = a->ai_next;
        }
        int ready = n ? poll(p, (nfds_t)n, a && n < 8 && left > 250 ? 250 : (int)left) : 0;
        for (int i = 0; ready > 0 && i < n; ++i) {
            int error = 1;
            if (!p[i].revents) continue;
            (void)getsockopt(p[i].fd, SOL_SOCKET, SO_ERROR, &error, &(socklen_t){ sizeof error });
            if (!error && won < 0) { won = p[i].fd, p[i--] = p[--n]; continue; }
            close(p[i].fd), p[i--] = p[--n];
        }
    }
    while (n) close(p[--n].fd);
    if (won >= 0) (void)fcntl(won, F_SETFL, fcntl(won, F_GETFL) & ~O_NONBLOCK);
    return won;
}

static int get(struct ereaderos_http *h, const char *url, long long from, const char *same, const char *agent, int redirects)
{
    char host[256], request[1600], head[8192];
    const char *path = strncmp(url, "https://", 8) ? nullptr : url + 8;
    size_t n = path ? strcspn(path, "/") : 0;
    *h = (struct ereaderos_http){ .fd = -1, .length = -1, .total = -1 };
    if (!n || n >= sizeof host || redirects > 5) return fail(h, "address");
    snprintf(host, sizeof host, "%.*s", (int)n, path);
    path += n;
    struct addrinfo hints = { .ai_socktype = SOCK_STREAM, .ai_flags = AI_ADDRCONFIG }, *found = nullptr;
    if (getaddrinfo(host, "443", &hints, &found)) return fail(h, "no network, or the address was not found");
    h->fd = dial(found);
    freeaddrinfo(found);
    if (h->fd < 0) return fail(h, "connection");
    struct timeval limit = { 20, 0 };
    (void)setsockopt(h->fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
    (void)setsockopt(h->fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof limit);
    static SSL_CTX *context;
    if (!context && (!(context = SSL_CTX_new(TLS_client_method())) ||
        SSL_CTX_load_verify_locations(context, getenv("EREADEROS_CA") ? getenv("EREADEROS_CA") : "/opt/koreader/data/ca-bundle.crt", nullptr) != 1)) return fail(h, "certificates");
    SSL_CTX_set_verify(context, SSL_VERIFY_PEER, nullptr);
    SSL *ssl = SSL_new(context);
    h->ssl = ssl;
    if (!ssl || SSL_set1_host(ssl, host) != 1 || SSL_set_tlsext_host_name(ssl, host) != 1 || SSL_set_fd(ssl, h->fd) != 1 ||
        SSL_connect(ssl) != 1) { errno = 0; return fail(h, "secure connection"); }
    char range[220] = "";
    if (from > 0) snprintf(range, sizeof range, "Range: bytes=%lld-\r\n%s%s%s", from, same && *same ? "If-Range: " : "", same && *same ? same : "", same && *same ? "\r\n" : "");
    else if (same && *same && !strpbrk(same, "\r\n")) /* a copy held: only what changed comes back */
        snprintf(range, sizeof range, "%s: %s\r\n", *same == '"' || !strncmp(same, "W/", 2) ? "If-None-Match" : "If-Modified-Since", same);
    n = (size_t)snprintf(request, sizeof request, "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: %s\r\n%s\r\n", *path ? path : "/", host, agent, range);
    if (n >= sizeof request || SSL_write(ssl, request, (int)n) != (int)n) return fail(h, "request");
    for (n = 0; n < sizeof head - 1 && (n < 4 || memcmp(head + n - 4, "\r\n\r\n", 4)); ++n)
        if (ereaderos_http_read(h, head + n, 1) != 1) return fail(h, "answer");
    head[n] = '\0';
    h->status = atoi(head + 9);
    const char *length = field(head, "content-length"), *tag = field(head, "etag"), *modified = field(head, "last-modified");
    if (length) h->length = atoll(length);
    if (modified) snprintf(h->modified, sizeof h->modified, "%.*s", (int)strcspn(modified, "\r\n"), modified);
    if (tag) { /* the ETag as sent, weak or strong, its trailing spaces off */
        int n = (int)strcspn(tag, "\r\n");
        while (n > 0 && (tag[n - 1] == ' ' || tag[n - 1] == '\t')) --n;
        snprintf(h->tag, sizeof h->tag, "%.*s", n, tag);
    }
    const char *span = field(head, "content-range");
    if (span && strncasecmp(span, "bytes ", 6)) span = nullptr;
    if (h->status == 206 && (!span || atoll(span + 6) != from)) return fail(h, "the server sent another part"); /* only the bytes asked for */
    const char *whole = span ? strchr(span + 6, '/') : nullptr;
    h->total = whole && whole[1] != '*' ? atoll(whole + 1) : h->status == 200 ? h->length : -1;
    char *next = field(head, "location");
    if (h->status / 100 == 3 && next) {
        char to[1200];
        next[strcspn(next, "\r\n")] = '\0';
        if (*next == '/') snprintf(to, sizeof to, "https://%s%s", host, next); /* a path on the same host */
        else if (*next == '?') snprintf(to, sizeof to, "https://%s%.*s%s", host, (int)strcspn(path, "?"), *path ? path : "/", next); /* the same path, new query */
        else if (!strncmp(next, "http://", 7)) snprintf(to, sizeof to, "https://%s", next + 7); /* never down to plain HTTP: up to HTTPS */
        else if (strncmp(next, "https://", 8)) { /* a path beside this one */
            int dir = (int)strcspn(path, "?");
            while (dir > 0 && path[dir - 1] != '/') --dir;
            snprintf(to, sizeof to, "https://%s%.*s%s", host, dir ? dir : 1, dir ? path : "/", next);
        }
        else snprintf(to, sizeof to, "%s", next);
        ereaderos_http_close(h);
        return get(h, to, from, same, agent, redirects + 1);
    }
    errno = 0;
    return h->status == 200 || (from > 0 && h->status == 206) ? 0 : fail(h, "the server answered no");
}

int ereaderos_https_get(struct ereaderos_http *h, const char *url, long long from, const char *same, const char *agent) { return get(h, url, from, same, agent, 0); }
