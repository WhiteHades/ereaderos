/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stddef.h>
#include <stdint.h>
/* A file with its folders; without data, a size only. Seconds of zero: now. */
void disk_put(const char *path, const void *data, size_t size, uint64_t seconds);
