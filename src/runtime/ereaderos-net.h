/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stddef.h>
#include <sys/types.h>

/* One HTTPS GET: certificates checked against KOReader's bundle, redirects followed, and an answer
 * resumed from a byte when `from` is above zero (206). `length` is the bytes still to come, or -1. */
/* `tag` is the answer's ETag as sent; given back as `same` (strong only), a resume is answered 206 only for that version.
 * `broken` says the stream ended in an error, not a clean close. */
struct ereaderos_http { int fd; void *ssl; int status; long long length; const char *error; char tag[128], modified[40]; bool broken; long long total; };
/* `total`: the whole file's size when the answer says it (Content-Range or a whole 200), else -1. */
/* `same`: the version held. From a byte, the part only of that version (If-Range); from the start, the
 * answer only if it changed (If-None-Match for an ETag, If-Modified-Since for a date), else status 304. */
int ereaderos_https_get(struct ereaderos_http *h, const char *url, long long from, const char *same, const char *agent);
ssize_t ereaderos_http_read(struct ereaderos_http *h, void *out, size_t size);
void ereaderos_http_close(struct ereaderos_http *h);
