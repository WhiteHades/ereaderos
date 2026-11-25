/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stddef.h>
#include <sys/types.h>

/* One HTTPS GET: certificates checked against KOReader's bundle, redirects followed, and an answer
 * resumed from a byte when `from` is above zero (206). `length` is the bytes still to come, or -1. */
struct ereaderos_http { int fd; void *ssl; int status; long long length; const char *error; };
int ereaderos_https_get(struct ereaderos_http *h, const char *url, long long from, const char *agent);
ssize_t ereaderos_http_read(struct ereaderos_http *h, void *out, size_t size);
void ereaderos_http_close(struct ereaderos_http *h);
