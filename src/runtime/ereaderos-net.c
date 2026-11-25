/* SPDX-License-Identifier: GPL-3.0-or-later */
/* HTTPS for updates and for books, on OpenSSL, which only the programs that need it load. */
#include "ereaderos-net.h"

#include <errno.h>
#include <netdb.h>
#include <openssl/ssl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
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

static int get(struct ereaderos_http *h, const char *url, long long from, const char *same, const char *agent, int redirects)
{
    char host[256], request[1600], head[8192];
    const char *path = strncmp(url, "https://", 8) ? nullptr : url + 8;
    size_t n = path ? strcspn(path, "/") : 0;
    *h = (struct ereaderos_http){ .fd = -1, .length = -1, .total = -1 };
    if (!n || n >= sizeof host || redirects > 5) return fail(h, "address");
    snprintf(host, sizeof host, "%.*s", (int)n, path);
    path += n;
    struct addrinfo hints = { .ai_socktype = SOCK_STREAM }, *found = nullptr;
    if (getaddrinfo(host, "443", &hints, &found)) return fail(h, "no network, or the address was not found");
    h->fd = socket(found->ai_family, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct timeval limit = { 20, 0 };
    (void)setsockopt(h->fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
    (void)setsockopt(h->fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof limit);
    int connected = h->fd < 0 ? -1 : connect(h->fd, found->ai_addr, found->ai_addrlen);
    freeaddrinfo(found);
    if (connected) return fail(h, "connection");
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
    n = (size_t)snprintf(request, sizeof request, "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: %s\r\n%s\r\n", *path ? path : "/", host, agent, range);
    if (n >= sizeof request || SSL_write(ssl, request, (int)n) != (int)n) return fail(h, "request");
    for (n = 0; n < sizeof head - 1 && (n < 4 || memcmp(head + n - 4, "\r\n\r\n", 4)); ++n)
        if (ereaderos_http_read(h, head + n, 1) != 1) return fail(h, "answer");
    head[n] = '\0';
    h->status = atoi(head + 9);
    const char *length = field(head, "content-length"), *tag = field(head, "etag");
    if (length) h->length = atoll(length);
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
