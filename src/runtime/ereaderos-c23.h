/* SPDX-License-Identifier: MIT */
#ifndef EREADEROS_C23_H
#define EREADEROS_C23_H

#if !defined(__STDC_VERSION__) || __STDC_VERSION__ != 202311L
#error "ereaderOS owned C requires ISO C23; draft and older modes are unsupported"
#endif

#include <limits.h>

static_assert(CHAR_BIT == 8, "ereaderOS device protocols require 8 bit bytes");
static_assert(sizeof(int) >= 4, "ereaderOS hardware values require 32 bit ints");

#endif
